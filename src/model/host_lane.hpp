#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/storage/owner.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "human_prompt_debug.hpp"
#include "closed_input.hpp"
#include "cache_anchor_book.hpp"
#include "settings_store.hpp"
#include "cache_configuration.hpp"
#include "selection_service.hpp"
#include "endpoint_configuration_service.hpp"
#include "endpoint_declaration.hpp"
#include "endpoint_policy_inventory.hpp"
#include "endpoint_catalogue_compiler.hpp"
#include "../control/model_selection_commit.hpp"
#include "binding_descriptor.hpp"
#include "usage_ledger.hpp"
#include "pal_native/model_host_values.hpp"
#include "pal_native/model_registry.hpp"
#include "pal_native/static_flow.hpp"
#include "pal_native/bind_once.hpp"
#include "pal_native/interop/uv/thread/start.hpp"
#include "../detail/blocking_replies.hpp"
#include <portal/extensions/flux_foundry/async.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include "../detail/notification.hpp"
#include <cstdlib>
#include <limits>
#include <map>
#include <deque>
#include <semaphore>
#include <set>
#include "async_observation.hpp"
#include "delay_book.hpp"
#include "keepalive_account.hpp"
#include "cache_reminder_book.hpp"
#include "cache_deadline.hpp"
#include "paid_cache_deadline.hpp"
#include "retry_attempt.hpp"
#include "recovery_binding.hpp"
#include "recovery_grant.hpp"
#include "recovery_transaction.hpp"
#include "generation_call.hpp"
#include "left_table.hpp"
#include "budget_book.hpp"
#include "budget_policy.hpp"
#include "compact_attempts.hpp"
#include "compact_unicode_decimal.hpp"
#include "count_projection.hpp"
#include "socket_owner.hpp"
#include "../security/secret_file_lane.hpp"
#define SM_DEF "host_stream_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model {
inline Failure portal_failure(portal::async_error error, Extent extent) {
    auto kind = error.code == std::errc::operation_canceled ||
                        error.code == std::errc::no_such_file_or_directory
                    ? FailureKind::closed
                    : FailureKind::unavailable;
    return host_failure(kind, extent, "native model invocation refused");
}
inline Failure request_failure(ir::Error error) {
    auto result = host_failure(FailureKind::invalid_request, Extent::not_submitted,
                               std::string(error.diagnostic));
    result.ir_error.emplace(error.kind);
    return result;
}
// The file a role's model HTTP is carried over, named once by the bridge that
// launched the resident (PAL_NATIVE_MODEL_ENTRY_SOCKET): an unshared network
// has no loopback in common with its host, so the Manager's model entry is a
// socket inside the role root. Unset or empty is ordinary TCP. Whatever is set
// reaches http::Pool::create as is; an unusable path refuses the mount there
// and never falls back to the host a URL names.
inline std::optional<std::string> model_entry_socket() {
    auto const* value = std::getenv("PAL_NATIVE_MODEL_ENTRY_SOCKET");
    if (value == nullptr || *value == '\0')
        return std::nullopt;
    return std::string(value);
}
inline std::variant<ir::RequestRef, Failure>
decode_host_request(std::string value, ir::MessageBatch right, ir::ToolBatch tools,
                    ir::FrozenInput input, std::vector<replay::MessageSlot> slots,
                    std::optional<ir::ResolvedPolicy> policy, ir::ActiveInput active) {
    auto decoded = replay::decode_request_envelope(
        value, transfer::move(slots), transfer::move(right), transfer::move(tools),
        transfer::move(input), policy, transfer::move(active));
    if (std::holds_alternative<ir::Error>(decoded))
        return request_failure(std::get<ir::Error>(transfer::move(decoded)));
    return std::get<ir::RequestRef>(transfer::move(decoded));
}
[[noreturn]] inline void host_invariant(char const* message) noexcept {
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    std::terminate();
}
struct HostStreamMachine final : jacquard::ModelHostStreamPhase::Machine<HostStreamMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(HostStreamMachine::validate_rulebook());
struct HostStreamAccess {
    BoundService service;
    StreamId lower;
    bool poll = false;
    HostNumber heartbeat_token{}; // one-time first-pull authority
};
struct LogicalJoinReceipt {
    HostNumber root{}, count{};
    std::optional<budget::Admission> admission{};
};
struct RecoveryCountBinding {
    RecoveryBindingRef binding;
    std::uint64_t ticket;
};
inline bool valid_human_tools(ir::RequestRef request, bool allows_calls) {
    if (!request)
        return false;
    if (!allows_calls)
        return ir::tool_definitions(&request->tools).empty() &&
               request->policy.tool_choice == "none";
    return request->policy.tool_choice == "none" || request->policy.tool_choice == "auto";
}
inline bool valid_compact_tools(ir::ToolBatch const* tools, std::string_view choice) noexcept {
    if (ir::tool_definitions(tools).empty())
        return choice == "none";
    return *tools && (*tools)->unique_names && (choice == "auto" || choice == "none");
}
struct HumanUsageEvidence {
    usage::Identity identity;
    Extent extent = Extent::unknown;
    std::optional<usage::Facts> facts{};
    bool success = false, invalid = false;
    std::optional<reminder::Capture> reminder{};
    bool capture_requested = false;
    std::string cache_turn{};
    std::optional<RetireCacheTurn> compact_retirement{};
    std::optional<keepalive::Usage> paid_usage{};
    std::string actual_provider{};
};
[[nodiscard]] inline usage::Facts human_usage_facts(ir::Usage const* v) {
    return {v->input_tokens,
            v->uncached_input_tokens,
            v->cached_input_tokens,
            v->cache_write_input_tokens,
            v->output_tokens,
            v->reasoning_tokens,
            v->reasoning_tokens_reported,
            v->cost,
            v->reported,
            v->input_accounting == "unknown",
            v->usage_anomaly,
            v->reported_fields};
}
class HostStreams {
    struct AssistantStream {
        std::optional<ir::AssistantPreviewRef> preview;
        std::map<std::string, ir::AssistantDeltaRef, std::less<>> calls;
        std::map<std::string, ItemKind, std::less<>> items;
    };
    struct Entry {
        BoundService service;
        HostStreamMachine phase;
        StreamId lower{0};
        bool poll = false;
        std::string cache_turn, capture_endpoint, recovery_endpoint;
        std::optional<Generate> recovery_origin;
        std::optional<RecoveryBindingRef> recovery_binding;
        std::optional<RecoveryPermit> recovery_attempt;
        std::optional<budget::RecoverySeed> recovery_seed;
        std::optional<LeftAccess> recovery_left, capture_left;
        std::optional<RecoveryCountBinding> recovery_count;
        HostNumber heartbeat_token{}, generation_call{}, generation_count_call{};
        std::optional<budget::Admission> generation_count_admission{};
        bool generation_count_seen = false;
        bool host_anchor_only = false;
        std::optional<anchor::Candidate> anchor_candidate;
        std::optional<anchor::Attempt> anchor_attempt;
        std::optional<anchor::Read> anchor_read;
        std::optional<HumanUsageEvidence> human;
        std::variant<AssistantStream, HostCountPolicy, compact::AttemptId> payload{
            std::in_place_index<0>};
        explicit Entry(BoundService binding) : service(transfer::move(binding)) {}
        Observed remember(Observed result) {
            if (generation_count_call.value) {
                if (auto* settled = std::get_if<budget::CountSettlement>(&result);
                    settled && settled->admission)
                    generation_count_admission.emplace(*settled->admission);
            }
            return result;
        }
        std::optional<compact::AttemptId> compact_effect() const noexcept {
            if (auto* id = std::get_if<compact::AttemptId>(&payload))
                return *id;
            if (auto* policy = std::get_if<HostCountPolicy>(&payload))
                if (auto* terms = std::get_if<compact::CountTerms>(policy))
                    return terms->attempt;
            return {};
        }
    };
    std::map<std::uint64_t, Entry> entries_;
    std::uint64_t next_ = 1;
    std::size_t capacity_;
    RecoveryOwnerId recovery_owner_;

  public:
    compact::Attempts compacts;
    anchor::Book anchors;
    explicit HostStreams(std::size_t capacity, RecoveryOwnerId recovery_owner)
        : capacity_(capacity), recovery_owner_(recovery_owner), compacts(capacity) {}
    template <class Receipt>
    Receipt settle_count(HostCountPolicy terms, budget::Tokens count, Extent extent) noexcept {
        return std::visit(
            [this, count, extent](auto value) -> Receipt {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, budget::CountTerms>)
                    return budget::settle_provider_count(value, count);
                else if constexpr (std::is_same_v<T, budget::SourcePrice>)
                    return budget::SourceTier{count, value.standard && count > value.standard};
                else {
                    auto result = compacts.settle(value, count, extent);
                    if (std::holds_alternative<compact::CountReceipt>(result))
                        return std::get<compact::CountReceipt>(transfer::move(result));
                    return Receipt(std::get<Failure>(transfer::move(result)));
                }
            },
            terms);
    }
    template <class Receipt>
    static Receipt settle_failed_count(HostCountPolicy terms, Failure failure) noexcept {
        if (auto* budget_terms = std::get_if<budget::CountTerms>(&terms)) {
            auto settled = budget::settle_count_failure(*budget_terms, transfer::move(failure));
            if (std::holds_alternative<budget::CountSettlement>(settled))
                return Receipt(std::get<budget::CountSettlement>(transfer::move(settled)));
            return Receipt(std::get<Failure>(transfer::move(settled)));
        }
        return Receipt(transfer::move(failure));
    }
    // Stream kinds are closed here. A heartbeat cannot carry an attempt
    // or a replay seed, and only an auxiliary request can open a compact.
    struct Generation {
        std::string cache_turn, capture_endpoint, recovery_endpoint;
        std::optional<Generate> origin;
        std::optional<RecoveryPermit> continuation;
        std::optional<budget::RecoverySeed> recovery_seed;
        std::optional<LeftAccess> recovery_left, capture_left;
        std::optional<anchor::Candidate> candidate;
        std::optional<HumanUsageEvidence> human;
    };
    struct Auxiliary {
        std::optional<HostCountPolicy> terms;
        std::optional<compact::AttemptId> submission;
        HostNumber generation_count_call;
        std::optional<HumanUsageEvidence> human;
    };
    struct Heartbeat {
        HostNumber token;
    };
    template <class Opening>
        requires(std::same_as<Opening, Generation> || std::same_as<Opening, Auxiliary> ||
                 std::same_as<Opening, RecoveryCountBinding> || std::same_as<Opening, Heartbeat>)
    std::optional<HostNumber> prepare(BoundService service, bool poll, Opening input) {
        if (!service || !next_ || entries_.size() >= capacity_)
            return {};
        auto number = next_++;
        if constexpr (std::same_as<Opening, Auxiliary>) {
            auto compact_effect = input.submission;
            if (!compact_effect && input.terms)
                if (auto* count = std::get_if<compact::CountTerms>(&*input.terms))
                    compact_effect.emplace(count->attempt);
            if (compact_effect && !compacts.open_physical(*compact_effect, number))
                return {};
        }
        auto [where, inserted] = entries_.try_emplace(number, transfer::move(service));
        if (!inserted)
            host_invariant("native model stream identity reused");
        auto* entry = &where->second;
        entry->poll = poll;
        if constexpr (std::same_as<Opening, Generation>) {
            entry->cache_turn.assign(std::exchange(input.cache_turn, {}));
            entry->capture_endpoint.assign(std::exchange(input.capture_endpoint, {}));
            entry->recovery_endpoint.assign(std::exchange(input.recovery_endpoint, {}));
            if (input.origin)
                entry->recovery_origin.emplace(*std::exchange(input.origin, {}));
            if (input.continuation)
                entry->recovery_attempt.emplace(*std::exchange(input.continuation, {}));
            entry->generation_call.value = input.recovery_seed && input.recovery_seed->facts
                                               ? input.recovery_seed->facts->generation_call
                                               : 0;
            if (input.recovery_seed)
                entry->recovery_seed.emplace(*std::exchange(input.recovery_seed, {}));
            if (input.recovery_left)
                entry->recovery_left.emplace(*std::exchange(input.recovery_left, {}));
            if (input.capture_left)
                entry->capture_left.emplace(*std::exchange(input.capture_left, {}));
            entry->host_anchor_only = input.candidate && !input.candidate->context.provider_scope;
            if (input.candidate)
                entry->anchor_candidate.emplace(*std::exchange(input.candidate, {}));
            if (input.human)
                entry->human.emplace(*std::exchange(input.human, {}));
        } else if constexpr (std::same_as<Opening, Auxiliary>) {
            entry->generation_count_call.value = input.generation_count_call.value;
            if (input.human)
                entry->human.emplace(*std::exchange(input.human, {}));
            if (input.terms)
                entry->payload.emplace<HostCountPolicy>(*input.terms);
            if (input.submission)
                entry->payload.emplace<compact::AttemptId>(*input.submission);
        } else if constexpr (std::same_as<Opening, RecoveryCountBinding>)
            entry->recovery_count.emplace(transfer::move(input));
        else
            entry->heartbeat_token.value = input.token.value;
        return HostNumber{number};
    }
    void publish(HostNumber number, StreamId lower, bool logical_retry) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() || (!lower.value && !logical_retry) ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Publish>())
            host_invariant("native model stream publication invariant");
        found->second.lower.value = lower.value;
    }
    void anchor_prepared(HostNumber number, GenerationEvidence const* evidence) {
        auto found = entries_.find(number.value);
        if (found == entries_.end())
            host_invariant("native anchor receipt lost stream");
        auto* entry = &found->second;
        if (entry->human && entry->human->reminder)
            entry->human->reminder.emplace(
                reminder::prepared(*std::exchange(entry->human->reminder, std::nullopt), evidence));
        if (!entry->anchor_candidate)
            return;
        entry->anchor_read.reset();
        entry->anchor_attempt.reset();
        if (auto attempt =
                anchors.prepared(number.value, *entry->anchor_candidate, evidence, anchor::now()))
            entry->anchor_attempt.emplace(*transfer::move(attempt));
    }
    std::optional<HumanUsageEvidence> human_evidence(HostNumber number) const {
        auto found = entries_.find(number.value);
        return found == entries_.end() ? std::nullopt : found->second.human;
    }
    bool host_anchor_only(HostNumber number) const {
        auto found = entries_.find(number.value);
        return found != entries_.end() && found->second.host_anchor_only;
    }
    void erase_anchor_endpoint(std::string endpoint) {
        anchors.erase_endpoint(endpoint);
        for (auto row = entries_.begin(); row != entries_.end(); ++row) {
            auto* entry = &row->second;
            if (entry->anchor_candidate && entry->anchor_candidate->endpoint == endpoint) {
                entry->anchor_candidate.reset();
                entry->anchor_attempt.reset();
                entry->anchor_read.reset();
            }
        }
    }
    Observed retry_joined(HostNumber number, StreamId lower,
                          std::unique_ptr<AttemptNotice> value) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() || !value ||
            !found->second.phase.dispatch<HostStreamMachine::Event::PullJoined>())
            host_invariant("native logical retry observation join invariant");
        found->second.lower.value = lower.value;
        if (auto* opened = std::get_if<AttemptOpened>(value.get()))
            anchor_prepared(number, &opened->evidence);
        return Observed(transfer::move(value));
    }
    void replace_lower(HostNumber number, StreamId lower) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            found->second.phase.state() != HostStreamMachine::State::Pulling)
            host_invariant("native retry lower publication invariant");
        found->second.lower.value = lower.value;
    }
    void refuse(HostNumber number) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Refuse>())
            host_invariant("native model stream refusal invariant");
        if (auto* attempt =
                found->second.recovery_attempt ? &*found->second.recovery_attempt : nullptr;
            attempt && !attempt->binding->finish(attempt->ticket))
            host_invariant("native recovery refusal ticket changed");
        if (auto* count = found->second.recovery_count ? &*found->second.recovery_count : nullptr;
            count && !count->binding->budget_joined(count->ticket))
            host_invariant("native recovery count refusal lost ticket");
        if (auto id = found->second.compact_effect();
            id && !compacts.join_physical(*id, number.value))
            host_invariant("native compact carrier join ticket changed");
        entries_.erase(found);
    }
    std::optional<HostStreamAccess> lookup(HostNumber number) const {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            (found->second.phase.state() != HostStreamMachine::State::Open &&
             found->second.phase.state() != HostStreamMachine::State::Pulling))
            return {};
        return HostStreamAccess{found->second.service, found->second.lower, found->second.poll};
    }
    std::variant<HostStreamAccess, Failure> begin_pull(HostNumber number, bool poll) {
        auto found = entries_.find(number.value);
        if (found == entries_.end())
            return host_failure(FailureKind::closed, Extent::unknown);
        auto* entry = &found->second;
        if (entry->poll != poll)
            return host_failure(FailureKind::unavailable, Extent::unknown,
                                "native model pull authority mismatch");
        if (!entry->phase.dispatch<HostStreamMachine::Event::BeginPull>())
            return host_failure(FailureKind::unavailable, Extent::unknown,
                                "native model pull already active");
        return HostStreamAccess{entry->service, entry->lower, entry->poll, entry->heartbeat_token};
    }
    void authorize_heartbeat(HostNumber number) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            found->second.phase.state() != HostStreamMachine::State::Pulling)
            host_invariant("native heartbeat first pull authority");
        found->second.heartbeat_token.value = 0;
    }
    Observed pull_joined(HostNumber number, Observation value) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::PullJoined>())
            host_invariant("native model pull join invariant");
        auto invalid = [](std::string_view reason) {
            return HostObservation(
                host_failure(FailureKind::protocol, Extent::submitted, std::string(reason)));
        };
        if (auto* count = found->second.recovery_count ? &*found->second.recovery_count : nullptr;
            count) {
            if (auto* reported = std::get_if<Counted>(&value)) {
                if (!count->binding->budget_report(count->ticket, reported->input_tokens))
                    return invalid("native recovery count receipt changed");
            } else if (auto* failed = std::get_if<Failure>(&value)) {
                if (!count->binding->budget_failed(count->ticket, *failed))
                    return invalid("native recovery count failure changed");
            } else if (std::holds_alternative<Cancelled>(value)) {
                if (!count->binding->budget_failed(
                        count->ticket, host_failure(FailureKind::closed, Extent::unknown,
                                                    "native recovery count cancelled")))
                    return invalid("native recovery count cancellation changed");
            } else if (!std::holds_alternative<Activity>(value)) {
                auto failed = host_failure(FailureKind::protocol, Extent::unknown,
                                           "unexpected native recovery count observation");
                if (!count->binding->budget_failed(count->ticket, failed))
                    return invalid("native recovery count protocol changed");
                return HostObservation(transfer::move(failed));
            }
            return HostObservation(transfer::move(value));
        }
        if (auto* terms = std::get_if<HostCountPolicy>(&found->second.payload)) {
            if (found->second.generation_count_call.value &&
                !std::holds_alternative<Activity>(value)) {
                if (found->second.generation_count_seen)
                    return invalid("native generation count terminal already observed");
                found->second.generation_count_seen = true;
            }
            if (auto* count = std::get_if<Counted>(&value))
                return found->second.remember(
                    settle_count<Observed>(*terms, count->input_tokens, Extent::submitted));
            if (std::holds_alternative<Failure>(value))
                return found->second.remember(settle_failed_count<Observed>(
                    *terms, std::get<Failure>(transfer::move(value))));
            if (std::holds_alternative<Activity>(value) || std::holds_alternative<Cancelled>(value))
                return HostObservation(transfer::move(value));
            return invalid("unexpected observation for budget count");
        }
        if (auto* human = found->second.human ? &*found->second.human : nullptr; human) {
            if (auto* completed = std::get_if<Completed>(&value)) {
                human->extent = Extent::submitted;
                if (!completed->response || completed->response->provider_response_count != 1)
                    human->invalid = true;
                else {
                    human->facts.emplace(human_usage_facts(&completed->response->usage));
                    human->success = completed->response->finish_reason != ir::Finish::error;
                    if (human->capture_requested && human->success) {
                        human->paid_usage.reset();
                        if (auto usage = reminder::paid_usage(&completed->response->usage))
                            human->paid_usage.emplace(*usage);
                        human->actual_provider.assign(completed->response->actual_provider);
                    }
                }
            } else if (auto* proposal = std::get_if<CompactionProposal>(&value)) {
                human->extent = Extent::submitted;
                if (!proposal->normalized_usage)
                    human->invalid = true;
                else {
                    human->facts.emplace(human_usage_facts(&*proposal->normalized_usage));
                    human->success = true;
                }
            } else if (auto* failure = std::get_if<Failure>(&value)) {
                if (human->extent != Extent::submitted || failure->extent == Extent::submitted)
                    human->extent = failure->extent;
                if (failure->evidence.usage)
                    human->facts.emplace(human_usage_facts(&*failure->evidence.usage));
            } else if (auto* activity = std::get_if<Activity>(&value)) {
                if (activity->wire_send || activity->http_status || activity->first_socket_frame)
                    human->extent = Extent::submitted;
            } else if (std::holds_alternative<TextDelta>(value) ||
                       std::holds_alternative<ReasoningDelta>(value) ||
                       std::holds_alternative<ItemCommitted>(value) ||
                       std::holds_alternative<ToolDelta>(value))
                human->extent = Extent::submitted;
        }
        if (auto* attempt = std::get_if<compact::AttemptId>(&found->second.payload)) {
            if (std::holds_alternative<CompactionProposal>(value)) {
                auto joined =
                    compacts.settle_submission(*attempt, &std::get<CompactionProposal>(value));
                if (joined.step.action != compact::Action::verify_successor)
                    return invalid(joined.step.diagnostic);
                if (joined.marker.value)
                    return OwnedCompactProposal{
                        std::exchange(joined.output, {}), transfer::move(joined).marker,
                        std::exchange(std::get<CompactionProposal>(value).usage, {}),
                        std::exchange(std::get<CompactionProposal>(value).diagnostics, {})};
            } else if (!std::holds_alternative<Activity>(value) &&
                       !std::holds_alternative<Failure>(value) &&
                       !std::holds_alternative<Cancelled>(value))
                return invalid("unexpected observation for compact submission");
            return HostObservation(transfer::move(value));
        }
        auto* entry = &std::get<AssistantStream>(found->second.payload);
        std::optional<ir::AssistantDelta> delta;
        std::optional<ir::AssistantDeltaRef> linked_call;
        if (auto* text = std::get_if<TextDelta>(&value))
            delta.emplace(ir::Text{text->text});
        else if (auto* reasoning = std::get_if<ReasoningDelta>(&value))
            delta.emplace(ir::Reasoning{reasoning->text, reasoning->redacted});
        else if (auto* tool = std::get_if<ToolDelta>(&value)) {
            auto existing = entry->calls.find(tool->call.call_id);
            if (existing != entry->calls.end()) {
                auto const* prior = &std::get<ir::ToolCall>(*existing->second.get());
                if (prior->name != tool->call.name ||
                    !budget::python_equal(&prior->arguments, &tool->call.arguments))
                    return invalid("native tool call changed after observation");
                return HostObservation(Activity{});
            }
            delta.emplace(tool->call);
        } else if (auto* item = std::get_if<ItemCommitted>(&value)) {
            auto existing = entry->items.find(item->item_id);
            if (existing != entry->items.end()) {
                if (existing->second != item->kind)
                    return invalid("native item changed kind");
                return HostObservation(Activity{});
            }
            if (item->tool_call_id) {
                auto call = entry->calls.find(*item->tool_call_id);
                if (call != entry->calls.end())
                    linked_call.emplace(call->second);
            }
            if (item->kind == ItemKind::tool_call && !linked_call)
                return invalid("native tool item missing typed call");
            static_assert(static_cast<int>(ItemKind::message) ==
                              static_cast<int>(ir::AssistantItemKind::message) &&
                          static_cast<int>(ItemKind::reasoning) ==
                              static_cast<int>(ir::AssistantItemKind::reasoning) &&
                          static_cast<int>(ItemKind::tool_call) ==
                              static_cast<int>(ir::AssistantItemKind::tool_call) &&
                          static_cast<int>(ItemKind::unknown) ==
                              static_cast<int>(ir::AssistantItemKind::unknown));
            delta.emplace(ir::AssistantItemCommit{
                item->item_id, static_cast<ir::AssistantItemKind>(item->kind), item->tool_call_id});
        }
        if (!delta) {

            if (auto* complete = std::get_if<Completed>(&value);
                found->second.anchor_attempt && complete && complete->response &&
                complete->response->finish_reason != ir::Finish::error)
                found->second.anchor_read.emplace(anchor::read_fact(&complete->response->usage));
            if (auto* attempt =
                    found->second.recovery_attempt ? &*found->second.recovery_attempt : nullptr;
                attempt) {
                if (auto* completed = std::get_if<Completed>(&value);
                    completed && !attempt->binding->accept(attempt->ticket, completed->response))
                    host_invariant("native recovery response ticket changed");
            }
            if (auto* completed = std::get_if<Completed>(&value);
                completed && completed->response && found->second.recovery_origin &&
                (completed->response->finish_reason == ir::Finish::length ||
                 (found->second.recovery_seed && found->second.recovery_seed->facts &&
                  found->second.recovery_seed->facts->context))) {
                auto recovery = RecoveryBindingRef::make(
                    recovery_owner_, found->second.service,
                    std::exchange(found->second.recovery_endpoint, {}),
                    *std::exchange(found->second.recovery_origin, std::nullopt),
                    completed->response, std::exchange(found->second.recovery_seed, {}),
                    std::exchange(found->second.recovery_left, {}));
                if (recovery)
                    found->second.recovery_binding.emplace(recovery);
                else
                    found->second.recovery_binding.reset();
                return HostObservation(
                    transfer::move(value), {}, {}, 0, {},
                    found->second.recovery_binding.value_or(RecoveryBindingRef{}));
            }
            return HostObservation(transfer::move(value));
        }
        auto sealed = ir::NativeValues::seal_assistant_delta(*transfer::move(delta));
        if (std::holds_alternative<ir::Error>(sealed))
            return invalid(std::get<ir::Error>(sealed).diagnostic);
        auto pin = std::get<ir::AssistantDeltaRef>(transfer::move(sealed));
        auto appended = ir::NativeValues::append_assistant_preview(
            entry->preview.value_or(ir::AssistantPreviewRef{}), pin);
        if (std::holds_alternative<ir::Error>(appended))
            return invalid(std::get<ir::Error>(appended).diagnostic);
        if (auto* tool = std::get_if<ToolDelta>(&value))
            entry->calls.emplace(tool->call.call_id, pin);
        else if (auto* item = std::get_if<ItemCommitted>(&value))
            entry->items.emplace(item->item_id, item->kind);
        entry->preview.emplace(std::get<ir::AssistantPreviewRef>(transfer::move(appended)));
        return HostObservation(transfer::move(value), transfer::move(pin), *entry->preview,
                               entry->items.size(),
                               transfer::move(linked_call).value_or(ir::AssistantDeltaRef{}), {});
    }
    bool pulling(HostNumber number) const noexcept {
        auto found = entries_.find(number.value);
        return found != entries_.end() &&
               found->second.phase.state() == HostStreamMachine::State::Pulling;
    }
    std::string cache_turn(HostNumber number) const {
        auto found = entries_.find(number.value);
        return found == entries_.end() ? std::string{} : found->second.cache_turn;
    }
    std::optional<LeftAccess> capture_left(HostNumber number) const {
        auto found = entries_.find(number.value);
        return found == entries_.end() ? std::nullopt : found->second.capture_left;
    }
    std::string capture_endpoint(HostNumber number) const {
        auto found = entries_.find(number.value);
        return found == entries_.end() ? std::string{} : found->second.capture_endpoint;
    }
    std::optional<HostStreamAccess> begin_close(HostNumber number) {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::BeginClose>())
            return {};
        return HostStreamAccess{found->second.service, found->second.lower, found->second.poll};
    }
    void close_failed(HostNumber number) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::CloseFailed>())
            host_invariant("native model stream close failure invariant");
    }
    LogicalJoinReceipt join(HostNumber number, bool accepted) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Join>())
            host_invariant("native model stream join invariant");
        if (accepted && found->second.anchor_attempt && found->second.anchor_read)
            anchors.observe(*std::exchange(found->second.anchor_attempt, std::nullopt),
                            *found->second.anchor_read, anchor::now());
        if (found->second.recovery_binding)
            (*found->second.recovery_binding)->joined();
        if (auto* attempt =
                found->second.recovery_attempt ? &*found->second.recovery_attempt : nullptr;
            attempt && !attempt->binding->finish(attempt->ticket))
            host_invariant("native recovery physical join ticket changed");
        if (auto* count = found->second.recovery_count ? &*found->second.recovery_count : nullptr;
            count && !count->binding->budget_joined(count->ticket))
            host_invariant("native recovery count physical join lost ticket");
        if (auto id = found->second.compact_effect();
            id && !compacts.join_physical(*id, number.value))
            host_invariant("native compact carrier join ticket changed");
        auto call =
            LogicalJoinReceipt{found->second.generation_call, found->second.generation_count_call,
                               found->second.generation_count_admission};
        entries_.erase(found);
        return call;
    }
    std::vector<HostNumber> open_ids() const {
        std::vector<HostNumber> ids;
        ids.reserve(entries_.size());
        for (auto row = entries_.cbegin(); row != entries_.cend(); ++row) {
            auto phase = row->second.phase.state();
            if (phase == HostStreamMachine::State::Open ||
                phase == HostStreamMachine::State::Pulling)
                ids.push_back({row->first});
        }
        return ids;
    }
    bool empty() const noexcept {
        return entries_.empty();
    }
};
class HostHttp final {
    std::unique_ptr<http::Pool> pool_;

  public:
    explicit HostHttp(std::unique_ptr<http::Pool> pool) : pool_(transfer::move(pool)) {}
    http::Admission submit(http::Request request) noexcept {
        return pool_->submit(transfer::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept {
        return pool_->next(id, transfer::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept {
        return pool_->cancel(id);
    }
    void shutdown() noexcept {
        pool_->shutdown();
    }
};
class HostWireStorage final : public ExchangeStorage {
  public:
    http::UploadChunk seal(std::string bytes) {
        return http::Pool::seal_upload_text_chunk(transfer::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t capacity) {
        if (!capacity)
            return {};
        auto bytes = pal::native_v1::storage::try_array<char>(capacity);
        if (!bytes)
            return {};
        return pal::native_v1::storage::try_owner<http::UploadArena>(
            pal::native_v1::transfer::move(bytes), capacity);
    }
};
class ModelHostState {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    struct PoolBinding {
        bool direct;
        std::string ca;
        flux_foundry::lite_ptr<HostHttp> value;
    };
    // A pool is anchored by its lane and pinned by each admitted generation.
    // Remove idle anchors outside transport callbacks. Detach a complete map
    // on final drain so every libuv handle can retire before the loop joins.
    struct PoolDirectory {
        using Pin = flux_foundry::lite_ptr<HostHttp>;
        using Index = std::map<std::string, PoolBinding, std::less<>>;
        Index index;
        struct Lookup {
            bool conflict;
            Pin value;
        };
        Lookup find(std::string_view scope, bool direct, std::string_view ca) const {
            auto it = index.find(scope);
            if (it == index.end())
                return {false, {}};
            if (it->second.direct != direct || it->second.ca != ca)
                return {true, {}};
            return {false, it->second.value};
        }
        auto size() const noexcept {
            return index.size();
        }
        void record(std::string scope, PoolBinding value) {
            index.emplace(transfer::move(scope), transfer::move(value));
        }
        Index idle() {
            Index detached;
            for (auto it = index.begin(); it != index.end();) {
                auto current = it++;
                if (current->second.value.use_count() == 1)
                    detached.insert(index.extract(current));
            }
            return detached;
        }
        Index detach() {
            return std::exchange(index, {});
        }
    };
    struct Mounted {
        MountPin source;
        std::optional<replay::CatalogBinding> catalog;
    };
    using MountIndex = std::map<std::string, Mounted, std::less<>>;
    static bool same_mount_catalog(std::optional<replay::CatalogBinding> const* a,
                                   std::optional<replay::CatalogBinding> const* b) noexcept {
        if (!*a || !*b)
            return !*a && !*b;
        return (*a)->owner == (*b)->owner && (*a)->generation == (*b)->generation &&
               (*a)->endpoint == (*b)->endpoint && (*a)->digest == (*b)->digest;
    }
    uv_loop_t* loop_; // owner-local libuv lifetime, no caller borrow
    lease::access::exclusive_access<Executor> ff_;
    settings::Store settings_;
    settings::SelectionService selection_;
    EndpointConfigurationService endpoint_configuration_;
    std::optional<EndpointConfigurationService::Plan> pending_catalog_;
    HostCatalogReceipt fail_catalog(Failure failure) {
        auto receipt = std::exchange(pending_catalog_->receipt, {});
        receipt.code = HostCatalogCode::effect;
        receipt.failure.emplace(transfer::move(failure));
        pending_catalog_.reset();
        return receipt;
    }
    struct PendingSelection {
        HostSelectionPrepare request;
        control::SelectionCommit ledger;
        HostSelectionReceipt receipt;
        HostSelectionReceipt finish(HostSelectionCode code, settings::SelectionReceipt storage,
                                    std::optional<Failure> error) const {
            return {code,
                    0,
                    receipt.access_settled,
                    receipt.access_rearmed,
                    receipt.keepalive_cleared,
                    receipt.transport_retired,
                    receipt.settings_committed,
                    receipt.published,
                    transfer::move(storage),
                    transfer::move(error)};
        }
        explicit PendingSelection(HostSelectionPrepare value)
            : request(transfer::move(value)),
              ledger({request.expected_active.value_or(""), request.access.input.endpoint,
                      request.level, request.digest, request.generation}) {}
    };
    void project_effort(settings::SelectionView* view) const {
        if (auto rules = endpoint_configuration_.effort_route(view->active))
            view->route.emplace(*transfer::move(rules));
        else
            view->route.reset();
    }
    std::optional<PendingSelection> pending_selection_;
    std::uint64_t next_selection_ticket_ = 1;
    HostSelectionReceipt fail_selection(HostSelectionCode code, std::optional<Failure> failure,
                                        settings::SelectionReceipt setting) {
        (void)pending_selection_->ledger.settle(control::SelectionEffect::fail);
        auto result =
            pending_selection_->finish(code, transfer::move(setting), transfer::move(failure));
        pending_selection_.reset();
        return result;
    }
    HostSelectionReceipt fail_selection(HostSelectionCode code) {
        return fail_selection(transfer::move(code), {}, {});
    }

    HostSelectionReceipt fail_selection(HostSelectionCode code, std::optional<Failure> failure) {
        return fail_selection(transfer::move(code), transfer::move(failure), {});
    }

    usage::Ledger usage_ledger_;
    std::map<std::uint64_t, generation_call::Call> generation_calls_;
    std::uint64_t next_generation_call_ = 1;
    bool matches_generation_call(HostNumber id, RecoveryBindingRef binding) const noexcept {
        auto found = generation_calls_.find(id.value);
        return found != generation_calls_.end() && found->second.invoking() &&
               !found->second.root_busy() && binding &&
               found->second.endpoint == binding->endpoint() &&
               found->second.generation == binding->catalogue_generation() &&
               binding->generation_call_id() == id.value;
    }
    bool complete_generation_call(HostNumber id) noexcept {
        auto found = generation_calls_.find(id.value);
        if (found == generation_calls_.end() || found->second.busy() ||
            !found->second.phase.dispatch<generation_call::Machine::Event::Finish>())
            return false;
        generation_calls_.erase(found);
        return true;
    }
    void settle_generation_opening(HostNumber call, HostGenerateResult const* result) noexcept {
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() ||
            !std::holds_alternative<generation_call::OpeningCredit>(found->second.root_effect))
            host_invariant("native generation opening credit changed");
        if (auto* opened = std::get_if<HostOpened>(result)) {
            if (!opened->id.value)
                host_invariant("native generation opening omitted carrier");
            found->second.root_effect.emplace<HostNumber>(opened->id);
        } else
            found->second.root_effect.emplace<std::monostate>();
    }
    void join_generation_carrier(HostNumber call, HostNumber carrier) noexcept {
        if (!call.value)
            return;
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end())
            host_invariant("native generation carrier lost logical owner");
        auto* exact = std::get_if<HostNumber>(&found->second.root_effect);
        if (!exact || exact->value != carrier.value)
            host_invariant("native generation carrier join changed identity");
        found->second.root_effect.emplace<std::monostate>();
    }
    void join_generation_effect(LogicalJoinReceipt receipt, HostNumber number) noexcept {
        join_generation_carrier(receipt.root, number);
        if (!receipt.count.value)
            return;
        auto found = generation_calls_.find(receipt.count.value);
        if (found == generation_calls_.end() || !found->second.budget.get().busy() ||
            found->second.budget.get().carrier.value != number.value)
            host_invariant("native generation count join changed identity");
        auto* gate = &found->second.budget.get();
        gate->carrier.value = 0;
        if (!gate->verdict(receipt.admission))
            host_invariant("native generation count join omitted verdict");
    }
    void settle_generation_count_opening(HostNumber call,
                                         HostBudgetOpening const* result) noexcept {
        if (!call.value)
            return;
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() || !found->second.budget.get().busy() ||
            found->second.budget.get().carrier.value)
            host_invariant("native generation count opening credit changed");
        auto* gate = &found->second.budget.get();
        if (auto* opened = std::get_if<HostOpened>(result)) {
            if (!opened->id.value)
                host_invariant("native count omitted carrier");
            gate->carrier.value = opened->id.value;
            return;
        }
        auto* settled = std::get_if<budget::CountSettlement>(result);
        if (!gate->verdict(settled ? settled->admission : std::nullopt))
            host_invariant("native generation count opening refused verdict");
    }
    void release_generation_recovery(HostNumber call, HostNumber recovery) noexcept {
        if (!call.value)
            return;
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() || found->second.recovery.value != recovery.value)
            host_invariant("native generation recovery credit changed");
        found->second.recovery.value = 0;
    }
    DelayBook delays_;
    keepalive::Book keepalive_account_;
    struct PaidSource {
        replay::CatalogBinding catalog;
        std::string turn;
    };
    struct PaidCarrier {
        std::uint64_t account, token;
        std::string epoch, binding;
        std::optional<PaidSource> source{};
    };
    std::optional<PaidCarrier> paid_carrier_;
    struct HotCompactClaim {
        budget::PaidHotCompact permit;
        HostNumber stream;
    };
    std::optional<HotCompactClaim> hot_claim_;
    struct PaidWork {
        keepalive::DeadlineKey key;
        usage::Identity identity;
        double started;
        std::uint64_t attempt;
        std::function<void(PaidHeartbeatReceipt)> done;
        std::optional<HostNumber> stream{};
        std::optional<ir::Usage> usage{};
        std::optional<unsigned> head{};
        std::string provider{}, rejection{};
        bool completed = false, stop = false;
        struct Physical {
            Extent extent = Extent::not_submitted;
            std::optional<Failure> failure, physical_cleanup;
        } receipt{};
        std::optional<PaidHeartbeatReceipt> settled{};
    };
    std::optional<PaidWork> paid_work_;
    std::optional<Task> paid_drain_;
    reminder::Book reminders_;

    flux_foundry::lite_ptr<HostWireStorage> storage_ =
        flux_foundry::make_lite_ptr<HostWireStorage>();
    flux_foundry::lite_ptr<HostSocketPool> socket_pool_;
    struct SecretBinding {
        security::SecretStoreSetup setup;
        flux_foundry::lite_ptr<security::HostSecretPort> port;
    };
    std::optional<SecretBinding> secrets_;
    IoPort<security::SecretIo> secret_port() const noexcept {
        return secrets_ ? IoPort<security::SecretIo>(secrets_->port) : IoPort<security::SecretIo>{};
    }

    PoolDirectory pool_directory_;
    lease::access::exclusive_access<PoolDirectory> pools_ = lease::access::make_rw(pool_directory_);
    struct MountDirectory {
        struct Known {
            bool same, full;
        };
        MountIndex index;
        Known lookup(MountRequest const* request,
                     std::optional<replay::CatalogBinding> const* catalog,
                     std::size_t capacity) const {
            auto found = index.find(request->endpoint());
            return {found != index.end() && request->matches(found->second.source) &&
                        same_mount_catalog(catalog, &found->second.catalog),
                    found == index.end() && index.size() >= capacity};
        }
        void publish(MountIndex replacement) {
            index.erase(replacement.begin()->first);
            index.merge(replacement);
        }
        std::vector<std::string> removed(std::set<std::string, std::less<>> const* desired) const {
            std::vector<std::string> result;
            for (auto item = index.cbegin(); item != index.cend(); ++item)
                if (!desired->contains(item->first))
                    result.push_back(item->first);
            return result;
        }
    };
    MountDirectory mounts_state_;
    lease::access::exclusive_access<MountDirectory> mounts_ = lease::access::make_rw(mounts_state_);
    Registry registry_;
    struct RetrySlot {
        retry::Attempt attempt;
        std::unique_ptr<AttemptNotice> pending;
        HostNumber timer{};
        RetrySlot(BoundService service, Generate command, RetryOptions options)
            : attempt(transfer::move(service), transfer::move(command), options.limit,
                      options.entropy) {}
    };
    std::map<std::uint64_t, RetrySlot> retries_; // sole FF owner; exact logical stream number
    using RetryDone = std::function<void(Observed)>;
    RetrySlot* retry_slot(HostNumber number) noexcept {
        auto found = retries_.find(number.value);
        return found == retries_.end() ? nullptr : &found->second;
    }

    RecoveryOwnerId const recovery_owner_;
    struct CompactProgram {
        GenerateOpening source;
        std::optional<GenerateOpening> pending;
        std::uint32_t timeout_ms;
        bool poll, busy = false;
        bool account_human = false;
    };
    std::map<std::uint64_t, std::unique_ptr<CompactProgram>> compact_programs_;
    using CompactDone = std::function<void(CompactProgramResult)>;
    struct RecoveryProgram {
        RecoveryBindingRef binding;
        RecoveryIssuer issuer{binding};
        recovery::Transaction transaction;
        std::optional<Completed> transformed;
        bool busy = false; // one outstanding FF effect credit, not a lifecycle phase
        HostNumber generation_call;
        RecoveryProgram(RecoveryBindingRef pin, recovery_policy::Input policy,
                        RecoveryFragment first, bool discard, HostNumber call)
            : binding(transfer::move(pin)), transaction(policy, transfer::move(first), discard),
              generation_call(call) {}
    };
    std::map<std::uint64_t, std::unique_ptr<RecoveryProgram>> recovery_programs_;
    std::uint64_t next_recovery_program_ = 1;
    using RecoveryDone = std::function<void(HostRecoveryProgramResult)>;
    RecoveryProgram* recovery_program(HostNumber id) noexcept {
        auto found = recovery_programs_.find(id.value);
        return found == recovery_programs_.end() ? nullptr : found->second.get();
    }
    HostStreams streams_state_;
    lease::access::exclusive_access<HostStreams> streams_ = lease::access::make_rw(streams_state_);
    LeftTable lefts_state_;
    lease::access::exclusive_access<LeftTable> lefts_ = lease::access::make_rw(lefts_state_);
    budget::Book budgets_state_;
    lease::access::exclusive_access<budget::Book> budgets_ = lease::access::make_rw(budgets_state_);
    struct KeepaliveSlot {
        HostNumber token;
        std::string endpoint;
        BoundService service;
        KeepaliveTicket ticket;
        std::optional<LeftAccess> left;
    };
    struct KeepaliveState {
        HostNumber latest_capture{};
        std::optional<KeepaliveSlot> slot;
        void invalidate(std::string_view endpoint) {
            if (slot && slot->endpoint == endpoint)
                slot.reset();
        }
        std::optional<KeepaliveSlot> current(HostNumber token) const {
            if (!slot || slot->token.value != token.value)
                return {};
            return slot;
        }
        std::optional<KeepaliveSlot> current(HostNumber token, std::string_view endpoint) const {
            if (!slot || slot->endpoint != endpoint)
                return {};
            return current(token);
        }
        std::optional<KeepaliveSlot> claim(HostNumber token, std::string_view endpoint,
                                           BoundService service) const {
            if (!slot || !slot->service.same_generation(service))
                return {};
            return current(token, endpoint);
        }
        std::optional<KeepaliveSlot> retire() {
            latest_capture.value = 0;
            return std::exchange(slot, {});
        }
        std::optional<KeepaliveSlot> drop(HostNumber token) {
            if (!slot || slot->token.value != token.value)
                return {};
            return std::exchange(slot, {});
        }
        void capture(HostNumber number, bool claimed) {
            latest_capture.value = number.value;
            if (claimed)
                slot.reset();
        }
        void install(KeepaliveSlot value) {
            slot.emplace(transfer::move(value));
        }
    };
    KeepaliveState keepalive_state_;
    lease::access::exclusive_access<KeepaliveState> keepalive_ =
        lease::access::make_rw(keepalive_state_);
    void invalidate_keepalive_endpoint(std::string_view endpoint) {
        keepalive_->invalidate(endpoint);
    }
    void abandon_keepalive() {
        keepalive_->retire();
    }
    bool left_current(std::optional<LeftAccess> left) {
        return !left || lefts_.borrow_ro()->current(*transfer::move(left));
    }
    bool heartbeat_current(HostNumber token) {
        auto slot = keepalive_.borrow_ro()->current(token);
        return slot && registry_.bind(slot->endpoint).same_generation(slot->service) &&
               left_current(slot->left);
    }
    // Retired-turn admission guard survives even a replacement SO. The
    // economic implementation's own scope book is not replicated here.
    struct ClosedCacheTurns {
        std::set<std::string, std::less<>> turns;
        std::deque<std::string> order;
        void insert(std::string const* turn) {
            if (!turns.insert(*turn).second)
                return;
            order.push_back(*turn);
            if (order.size() > 256) {
                turns.erase(order.front());
                order.pop_front();
            }
        }
    };
    ClosedCacheTurns closed_cache_turns_state_;
    lease::access::exclusive_access<ClosedCacheTurns> closed_cache_turns_ =
        lease::access::make_rw(closed_cache_turns_state_);
    bool cache_turn_closed(std::string_view turn) {
        return !turn.empty() && closed_cache_turns_.borrow_ro()->turns.contains(turn);
    }
    struct DrainWaiter {
        HostNumber number;
        Task resume;
    };
    std::optional<DrainWaiter> drain_waiter_;
    std::size_t capacity_;
    // One immutable blueprint per operation result type, borrowed for every
    // Portal invocation. The .so lifetime is still pinned by BoundInvocation,
    // and each FF runner receives a fresh owning invocation value.
    template <class R>
    inline static const auto invocation_flow =
        flux_foundry::make_blueprint<BoundInvocation<R>, portal::async_error>() |
        ff_static::await_inline<portal::ff::invocation_awaitable<BoundInvocation<R>>>() |
        flux_foundry::end();
    template <class R, class Done> struct InvocationReceiver {
        using value_type = flux_foundry::result_t<R, portal::async_error>;
        Extent extent;
        Done done;
        void emplace(value_type value) noexcept {
            if (value.has_value())
                done(transfer::move(value).value());
            else
                done(R(portal_failure(transfer::move(value).error(), extent)));
        }
    };
    // FF may copy a receiver. For move-only completions keep the receiver
    // in one owner cell and pass FF its ticket. Release the cell before
    // resuming so the callback can start another invocation immediately.
    struct InvocationTicket {
        std::size_t slot;
        std::uint64_t incarnation;
    };
    using InvocationValue = ::pal::native_v1::detail::ReplyValue<1024>;
    struct InvocationSlot {
        std::uint64_t incarnation = 0;
        flux_foundry::inplace_t<InvocationValue> value;
    };
    struct InvocationSlots {
        std::vector<InvocationSlot> slots;
        template <class Handler> InvocationTicket retain(std::uint64_t id, Handler handler) {
            std::size_t index = 0;
            while (index < slots.size() && slots[index].value)
                ++index;
            if (index == slots.size())
                slots.emplace_back();
            slots[index].incarnation = id;
            slots[index].value.emplace(transfer::move(handler));
            return {index, id};
        }
        template <class Handler> Handler take(InvocationTicket ticket) noexcept {
            if (ticket.slot >= slots.size())
                host_invariant("native invocation ticket outside registry");
            auto* slot = &slots[ticket.slot];
            if (!slot->value || slot->incarnation != ticket.incarnation)
                host_invariant("native invocation ticket not owned");
            return slot->value.steal().template take<Handler>();
        }
    };
    struct InvocationPort {
        // FF receivers lease this fixed address. Only the host loop may submit
        // or reclaim tickets. Neither the registry nor its ownership escapes.
        using Writer = lease::access::exclusive_access<InvocationSlots>;
        std::unique_ptr<Writer> const slots;
        explicit InvocationPort(Writer owner)
            : slots(std::make_unique<Writer>(transfer::move(owner))) {}
        template <class Handler> InvocationTicket retain(std::uint64_t id, Handler handler) const {
            return (*slots)->retain(id, transfer::move(handler));
        }
        template <class Handler> Handler take(InvocationTicket ticket) const noexcept {
            return (*slots)->template take<Handler>(ticket);
        }
    };
    InvocationSlots invocation_slots_;
    InvocationPort invocation_port_{lease::access::make_rw(invocation_slots_)};
    using InvocationAccess = lease::access::shared_access<InvocationPort const>;
    InvocationAccess invocation_access_ = lease::access::make_ro(std::as_const(invocation_port_));
    std::uint64_t next_invocation_ = 1;
    template <class Receiver> struct TicketInvocationReceiver {
        using value_type = typename Receiver::value_type;
        InvocationAccess mailbox;
        InvocationTicket ticket;
        void emplace(value_type result) noexcept {
            auto receiver = mailbox->template take<Receiver>(ticket);
            receiver.emplace(transfer::move(result));
        }
    };
    template <class R, class Done>
    void invoke(BoundInvocation<R> operation, Extent extent, Done done) {
        using Receiver = InvocationReceiver<R, Done>;
        if constexpr (std::is_nothrow_copy_constructible_v<Receiver>) {
            auto runner = flux_foundry::make_fast_runner_view(
                invocation_flow<R>, Receiver{extent, transfer::move(done)});
            runner(transfer::move(operation));
        } else {
            // Refuse before Portal submission, including for pull/close.
            if (next_invocation_ == std::numeric_limits<std::uint64_t>::max()) {
                done(R(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native invocation ticket exhausted")));
                return;
            }
            auto ticket = invocation_access_->retain(next_invocation_++,
                                                     Receiver{extent, transfer::move(done)});
            auto runner = flux_foundry::make_fast_runner_view(
                invocation_flow<R>, TicketInvocationReceiver<Receiver>{invocation_access_, ticket});
            runner(transfer::move(operation));
        }
    }
    void defer(Task task) noexcept {
        if (ff_->try_dispatch_batch(&task, 1) != 1)
            host_invariant("native model drain continuation admission invariant");
    }
    template <class F> void defer(F fn) noexcept {
        defer(Task{transfer::move(fn)});
    }
    void shutdown_pools() {
        socket_pool_->shutdown();
        auto detached = pools_->detach();
        for (auto it = detached.begin(); it != detached.end(); ++it)
            it->second.value->shutdown();
    }
    struct Drain {
        std::optional<std::vector<HostNumber>> ids;
        std::size_t index = 0;
        std::function<void(RegistryJoin)> finish;
        explicit Drain(std::function<void(RegistryJoin)> callback)
            : finish(transfer::move(callback)) {}
    };
    // A host has exactly one final drain. Its owner retains the state until
    // the existing lower joins complete; FF callbacks need no lifetime pin.
    std::unique_ptr<Drain> drain_;
    void advance() {
        if (!drain_ || !drain_->ids)
            host_invariant("native model drain missing");
        if (drain_->index == drain_->ids->size()) {
            auto result = registry_.shutdown();
            // Even a successful registry join leaves the host's last pool
            // pins alive. Waiting for state destruction would wait on uv_run
            // while those very pools still keep the loop alive.
            shutdown_pools();
            auto finished = std::exchange(drain_, {});
            finished->finish(result);
            return;
        }
        auto id = (*drain_->ids)[drain_->index];
        if (streams_.borrow_ro()->pulling(id)) {
            // Wait for the exact existing Portal completion, not a duplicate pull.
            if (drain_waiter_)
                host_invariant("native model drain waiter reused");
            drain_waiter_.emplace(DrainWaiter{id, Task{[this]() noexcept { advance(); }}});
            cancel(id, [this](CancelResult result) noexcept {
                if (std::holds_alternative<Failure>(result)) {
                    std::fputs(
                        "native model host: abandoned pull cancel refused, shutting down pools\n",
                        stderr);
                    shutdown_pools();
                }
            });
            return;
        }
        ++drain_->index;
        close(
            id,
            [this](CloseResult result) noexcept {
                if (std::holds_alternative<Failure>(result))
                    std::fputs("native model host: abandoned stream close unresolved\n", stderr);
                // Never collect an image on its own completion callback stack.
                defer([this]() noexcept { advance(); });
            },
            GenerationDisposition::discard, true);
    }

    template <class Done> struct TransportRetirement {
        std::vector<BoundService> services;
        std::size_t index = 0;
        std::optional<Failure> error;
        Done done;
    };
    template <class Done> void retire_transports(std::unique_ptr<TransportRetirement<Done>> batch) {
        if (batch->index == batch->services.size()) {
            if (batch->error)
                batch->done(CloseResult(*std::exchange(batch->error, std::nullopt)));
            else
                batch->done(CloseResult(Joined{}));
            return;
        }
        auto stage = std::exchange(batch, {});
        auto service = stage->services[stage->index++];
        auto operation = service.deactivate_transport({});
        invoke(transfer::move(operation), Extent::not_submitted,
               ff_static::bind_once(
                   [this](auto batch, CloseResult result) noexcept {
                       if (std::holds_alternative<Failure>(result) && !batch->error)
                           batch->error.emplace(std::get<Failure>(transfer::move(result)));
                       auto refused = batch->done;
                       Task continuation{ff_static::bind_once(
                           [this](auto pending) noexcept {
                               this->retire_transports(std::exchange(pending, {}));
                           },
                           std::exchange(batch, {}))};
                       if (ff_->try_dispatch_batch(&continuation, 1) != 1)
                           refused(CloseResult(
                               host_failure(FailureKind::unavailable, Extent::not_submitted,
                                            "transport retirement continuation refused")));
                   },
                   std::exchange(stage, {})));
    }

    struct CacheRetirementTicket {
        std::size_t slot;
        std::uint64_t incarnation;
    };
    struct CacheRetirement {
        std::uint64_t incarnation;
        RetireCacheTurn command;
        std::vector<BoundService> services;
        std::size_t index = 0;
        std::uint64_t scopes = 0;
        std::optional<Failure> error;
        std::function<void(CacheRetireResult)> finish;
        CacheRetirement(std::uint64_t id, RetireCacheTurn input, std::vector<BoundService> values,
                        std::function<void(CacheRetireResult)> completion)
            : incarnation(id), command(transfer::move(input)), services(transfer::move(values)),
              finish(transfer::move(completion)) {}
    };
    // One preallocated slot per admitted host operation. Exact incarnation
    // prevents a stale continuation from acquiring a reused slot. No callback
    // owns the transaction or copies its completion.
    struct CacheRetirements {
        using Step = std::variant<BoundInvocation<CacheRetireResult>, CacheRetireResult>;
        std::vector<std::unique_ptr<CacheRetirement>> slots;
        explicit CacheRetirements(std::size_t count) : slots(count) {}
        std::optional<std::size_t> available() const noexcept {
            auto found = std::find(slots.begin(), slots.end(), nullptr);
            if (found == slots.end())
                return {};
            return static_cast<std::size_t>(found - slots.begin());
        }
        void verify(CacheRetirementTicket ticket) const noexcept {
            if (ticket.slot >= slots.size() || !slots[ticket.slot] ||
                slots[ticket.slot]->incarnation != ticket.incarnation)
                host_invariant("native cache retirement ticket lost");
        }
        void open(CacheRetirementTicket ticket, std::unique_ptr<CacheRetirement> batch) noexcept {
            if (ticket.slot >= slots.size() || slots[ticket.slot] || !batch ||
                batch->incarnation != ticket.incarnation)
                host_invariant("native cache retirement slot reused");
            slots[ticket.slot].reset(batch.release());
        }
        std::unique_ptr<CacheRetirement> finish(CacheRetirementTicket ticket) noexcept {
            verify(ticket);
            return std::exchange(slots[ticket.slot], {});
        }
        Step advance(CacheRetirementTicket ticket) {
            verify(ticket);
            auto* batch = slots[ticket.slot].get();
            if (batch->index != batch->services.size())
                return batch->services[batch->index++].retire_cache_turn(batch->command);
            if (batch->error)
                return CacheRetireResult(*std::exchange(batch->error, std::nullopt));
            return CacheRetireResult(CacheTurnRetired{batch->scopes});
        }
        void record(CacheRetirementTicket ticket, CacheRetireResult result) {
            verify(ticket);
            auto* current = slots[ticket.slot].get();
            if (auto* retired = std::get_if<CacheTurnRetired>(&result)) {
                if (retired->scopes > std::numeric_limits<std::uint64_t>::max() - current->scopes) {
                    if (!current->error)
                        current->error.emplace(host_failure(FailureKind::protocol,
                                                            Extent::not_submitted,
                                                            "native cache retirement extent"));
                } else
                    current->scopes += retired->scopes;
            } else if (!current->error)
                current->error.emplace(std::get<Failure>(transfer::move(result)));
        }
        std::optional<Failure> take_error(CacheRetirementTicket ticket) noexcept {
            verify(ticket);
            return std::exchange(slots[ticket.slot]->error, {});
        }
    };
    CacheRetirements cache_retirements_state_;
    lease::access::exclusive_access<CacheRetirements> cache_retirements_ =
        lease::access::make_rw(cache_retirements_state_);
    std::uint64_t next_cache_retirement_ = 1;
    void finish_cache_retirement(CacheRetirementTicket ticket, CacheRetireResult result) noexcept {
        auto finished = cache_retirements_->finish(ticket);
        finished->finish(transfer::move(result));
    }
    void retire_next(CacheRetirementTicket ticket) {
        auto next = cache_retirements_->advance(ticket);
        if (std::holds_alternative<CacheRetireResult>(next)) {
            finish_cache_retirement(ticket, std::get<CacheRetireResult>(transfer::move(next)));
            return;
        }
        invoke(std::get<0>(transfer::move(next)), Extent::not_submitted,
               [this, ticket](CacheRetireResult result) noexcept {
                   cache_retirements_->record(ticket, transfer::move(result));
                   Task continuation{[this, ticket]() noexcept { retire_next(ticket); }};
                   if (ff_->try_dispatch_batch(&continuation, 1) != 1) {
                       // Turn admission remains fenced; preserve the first real refusal.
                       auto error = cache_retirements_->take_error(ticket);
                       finish_cache_retirement(
                           ticket,
                           CacheRetireResult(
                               error ? *transfer::move(error)
                                     : host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "cache retirement continuation refused")));
                   }
               });
    }

  public:
    ModelHostState(uv_loop_t* loop, Executor* ff, std::size_t capacity, RecoveryOwnerId owner)
        : loop_(loop), ff_(lease::access::make_rw(*ff)), endpoint_configuration_(owner.value()),
          delays_(loop, capacity),
          socket_pool_(flux_foundry::make_lite_ptr<HostSocketPool>(loop, capacity)),
          recovery_owner_(owner), streams_state_(capacity, recovery_owner_),
          lefts_state_(capacity * 4), budgets_state_(std::size_t{256}), capacity_(capacity),
          cache_retirements_state_(capacity) {}
    HostTextEndpointReceipt capture_text_endpoint(HostTextEndpointQuery value) const {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.capture_text_endpoint(transfer::move(value),
                                                             selection_.active());
    }
    HostCatalogueBindingReceipt read_catalogue_binding(HostCatalogueRouteQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.catalogue_binding(transfer::move(value),
                                                         selection_.active());
    }
    HostCatalogueRouteReceipt select_catalogue_route(HostCatalogueRouteQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.select_route(transfer::move(value), selection_.active());
    }
    HostCatalogueViewReceipt read_catalogue_view(HostCatalogueViewQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.catalogue_view(value, selection_.active());
    }
    HostCatalogueReminderReceipt
    read_catalogue_reminder(HostCatalogueReminderQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        if (!std::isfinite(value.now) || value.now < 0.)
            return {HostCatalogCode::invalid};
        auto target = endpoint_configuration_.reminder_target(value, selection_.active());
        if (std::holds_alternative<HostCatalogueReminderReceipt>(target))
            return std::get<HostCatalogueReminderReceipt>(transfer::move(target));
        auto observed =
            reminders_.apply({reminder::Action::snapshot,
                              {"pal:resident", std::get<std::string>(transfer::move(target))},
                              value.now});
        if (observed.code != reminder::Code::ok)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok, value.generation, HostCatalogueReminderReason::observed,
                transfer::move(observed)};
    }
    HostCatalogueCacheReceipt read_catalogue_cache_snapshot(HostCatalogueViewQuery value) noexcept {
        // Cache declarations belong to the committed catalogue, not selection.
        // A pending model/effort transaction cannot alter this value.
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.cache_snapshot(value);
    }
    HostCatalogueMetadataReceipt read_catalogue_metadata(HostCatalogueRouteQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.metadata_snapshot(transfer::move(value),
                                                         selection_.active());
    }
    std::optional<std::string> active_catalogue_model() const {
        return endpoint_configuration_.model_identity(selection_.active());
    }
    HostCatalogueSettingsReceipt
    capture_catalogue_settings(HostCatalogueSettingsQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        if (value.generation != endpoint_configuration_.generation())
            return {HostCatalogCode::stale};
        std::optional<std::string> cache;
        if (value.inventory) {
            auto frozen = endpoint_configuration_.cache_snapshot({value.generation});
            if (frozen.code != HostCatalogCode::ok)
                return {frozen.code};
            cache.emplace(transfer::move(frozen).snapshot);
        }
        auto query = endpoint_configuration_.settings_capture(value.inventory,
                                                              std::exchange(value.timestamp, {}));
        if (!query)
            return {HostCatalogCode::invalid};
        auto receipt = selection_.apply(&settings_, *transfer::move(query));
        if (receipt.view)
            project_effort(&*receipt.view);
        auto allowed =
            receipt.rejected_declaration
                ? endpoint_configuration_.selection_allowed(*receipt.rejected_declaration)
                : std::vector<std::string>{};
        return {HostCatalogCode::ok, transfer::move(receipt), transfer::move(allowed),
                transfer::move(cache)};
    }
    HostCatalogueOutputReceipt read_catalogue_output(HostCatalogueOutputQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.output_budget(transfer::move(value), selection_.active());
    }
    HostCatalogueEffortReadReceipt read_catalogue_effort(HostCatalogueEffortRead value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        if (value.generation != endpoint_configuration_.generation())
            return {HostCatalogCode::stale};
        std::vector<settings::EffortQuery> queries;
        if (value.inventory) {
            if (value.preferred)
                return {HostCatalogCode::invalid};
            auto capture =
                endpoint_configuration_.settings_capture(true, std::exchange(value.timestamp, {}));
            if (!capture)
                return {HostCatalogCode::invalid};
            return read_effort_entries(std::exchange(capture->entries, {}));
        } else {
            auto route = endpoint_configuration_.select_route(
                {value.generation, std::exchange(value.preferred, {}), false}, selection_.active());
            if (route.code != HostCatalogCode::ok)
                return {route.code};
            if (!route.endpoint)
                return {};
            auto query =
                endpoint_configuration_.effort_query(std::exchange(*route.endpoint, {}), false, {});
            if (!query)
                return {HostCatalogCode::invalid};
            queries.push_back(*transfer::move(query));
        }
        return read_effort_entries(transfer::move(queries));
    }
    HostCatalogueEffortReadReceipt read_effort_entries(std::vector<settings::EffortQuery> queries) {
        HostCatalogueEffortReadReceipt result;
        result.entries.reserve(queries.size());
        for (auto entry : transfer::Drain{transfer::move(queries)}) {
            auto endpoint = entry.endpoint;
            auto persist = entry.persist;
            auto resolved = settings::resolve_effort(&settings_, transfer::move(entry));
            if (!resolved.storage)
                return {HostCatalogCode::ok, transfer::move(resolved).storage,
                        transfer::move(result).entries};
            bool committed = resolved.declaration_valid && persist && resolved.needs_persistence &&
                             resolved.effective.has_value();
            if (resolved.storage.extent !=
                (committed ? settings::Extent::committed : settings::Extent::not_applied)) {
                resolved.storage.code = settings::Code::invalid;
                return {HostCatalogCode::ok, transfer::move(resolved).storage,
                        transfer::move(result).entries};
            }
            if (!resolved.declaration_valid) {
                auto allowed = endpoint_configuration_.selection_allowed(endpoint);
                return {HostCatalogCode::ok,
                        {},
                        transfer::move(result).entries,
                        transfer::move(endpoint),
                        transfer::move(allowed)};
            }
            auto row = endpoint_configuration_.effort_entry(transfer::move(endpoint),
                                                            transfer::move(resolved).effective);
            if (!row)
                return {HostCatalogCode::invalid};
            result.entries.push_back(*transfer::move(row));
        }
        return result;
    }
    HostCatalogueEffortReceipt write_catalogue_effort(HostCatalogueEffortCommit value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        auto route = endpoint_configuration_.select_route(
            {value.generation, std::exchange(value.endpoint, {}), false}, selection_.active());
        if (route.code != HostCatalogCode::ok)
            return {route.code};
        if (!route.endpoint)
            return {HostCatalogCode::invalid};
        auto levels = endpoint_configuration_.selection_levels(*route.endpoint);
        if (value.timestamp.empty() ||
            !endpoint_configuration_.selection_level(*route.endpoint, value.level))
            return {HostCatalogCode::invalid, std::exchange(route.endpoint, {}),
                    transfer::move(levels)};
        auto setting =
            selection_.apply(&settings_, settings::Write{{settings::Kind::effort, *route.endpoint},
                                                         std::exchange(value.level, {}),
                                                         std::exchange(value.timestamp, {})});
        return {HostCatalogCode::ok, transfer::move(route).endpoint, transfer::move(levels),
                transfer::move(setting)};
    }
    HostCatalogReplayReceipt catalog_replay_policy(HostCatalogReplayQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.replay_policy(transfer::move(value));
    }
    HostGenerationPolicyReceipt compile_catalog_policy(HostGenerationPolicyQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.compile_policy(
            transfer::move(value), [this](settings::EffortQuery query) {
                return settings::resolve_effort(&settings_, transfer::move(query));
            });
    }
    bool catalog_current(std::optional<replay::CatalogBinding> value,
                         std::string_view endpoint) const noexcept {
        return !value || (!pending_catalog_ && value->endpoint == endpoint &&
                          endpoint_configuration_.matches(*transfer::move(value)));
    }
    [[nodiscard]] bool valid_handoff(replay::CatalogBinding const* source,
                                     HostPortableHandoff const* handoff) const noexcept {
        auto const* target = &handoff->target;
        return source->owner == target->owner && source->generation == target->generation &&
               source->endpoint != target->endpoint && catalog_current(*target, target->endpoint) &&
               compact_route(*target).has_value() && bound_mount(*target).has_value();
    }
    [[nodiscard]] std::optional<HostCompactRoute>
    compact_route(replay::CatalogBinding binding) const noexcept {
        if (pending_catalog_)
            return {};
        return endpoint_configuration_.compact_route(transfer::move(binding));
    }
    // Maximize the visible checkpoint subject to its own output reservation.
    // The same resolved allowance is used for preflight and submission.
    bool bound_semantic_output(replay::CatalogBinding binding, std::uint64_t visible,
                               std::uint64_t margin, policy::RetainedDecision* decision) const {
        auto rules = endpoint_configuration_.budget_rules(transfer::move(binding));
        if (!rules || !visible || !decision->resolved)
            return false;
        auto allowance = [limit = decision->resolved->max_output_tokens](std::uint64_t n) {
            return std::min(limit, n + std::max<std::uint64_t>(2048, (n + 3) / 4));
        };
        std::uint64_t low = 1, high = std::min<std::uint64_t>(20000, visible);
        while (low < high) {
            auto mid = low + (high - low + 1) / 2;
            budget::Limits limits{rules->window, rules->max_input, allowance(mid),
                                  margin,        rules->standard,  rules->watermark,
                                  false,         rules->counter,   true};
            auto target = budget::bind_limits({{}, limits}).target;
            if (!target || mid <= target / 2)
                low = mid;
            else
                high = mid - 1;
        }
        auto output = allowance(low);
        if (decision->resolved->thinking_budget_tokens &&
            *decision->resolved->thinking_budget_tokens >= output)
            return false;
        decision->decision.output = output;
        decision->resolved->max_output_tokens = output;
        return true;
    }
    settings::Reply apply_settings(settings::Command value) noexcept {
        return settings_.apply(transfer::move(value));
    }
    settings::SnapshotReceipt snapshot_settings(settings::SnapshotCommand value) noexcept {
        return settings_.snapshot(transfer::move(value));
    }
    cache_configuration::Receipt configure_cache(cache_configuration::Command value) noexcept {
        auto writing = !value.patch.empty();
        auto request = cache_configuration::command(std::exchange(value.patch, {}),
                                                    std::exchange(value.timestamp, {}));
        if (!request)
            return {{settings::Code::invalid}};
        return cache_configuration::complete(settings_.snapshot(*transfer::move(request)), writing);
    }
    keepalive::DeadlineResult
    observe_paid_deadline(cache_configuration::View settings,
                          std::optional<reminder::DeadlineResult> estimated, double now) {
        using Refusal = keepalive::DeadlineRefusal;
        if (!settings.enabled)
            return Refusal::disabled;
        auto* plan = estimated ? std::get_if<reminder::DeadlinePlan>(&*estimated) : nullptr;
        if (!plan)
            return Refusal::no_estimate;
        if (!paid_carrier_ || !paid_carrier_->source)
            return Refusal::absent;
        auto const* paid = &*paid_carrier_;
        auto const* source = &*paid->source;
        if (pending_catalog_ || pending_selection_ ||
            !endpoint_configuration_.matches(source->catalog) ||
            source->catalog.generation != plan->key.catalogue ||
            source->catalog.endpoint != plan->key.endpoint || paid->epoch != plan->key.epoch ||
            paid->binding != plan->key.binding)
            return Refusal::stale;
        if (!heartbeat_current({paid->token}))
            return Refusal::stale;
        auto account = keepalive_account_.apply(
            {keepalive::Action::snapshot, paid->account, paid->epoch, paid->binding, now});
        keepalive::DeadlineKey key{plan->key, paid->account, paid->token, source->turn};
        return keepalive::plan_deadline(transfer::move(settings), std::exchange(*plan, {}),
                                        transfer::move(key), transfer::move(account), now);
    }
    // Read-only economic admission, tied to the already paid physical
    // carrier and committed catalogue. The actual submit edge rechecks it.
    budget::PaidHotCompactCheck check_hot_compact(budget::PaidHotCompact input,
                                                  replay::CatalogBinding binding) {
        using Check = budget::PaidHotCompactCheck;
        if (paid_work_ || hot_claim_ || !std::isfinite(input.expires_at))
            return Check::unavailable;
        if (!paid_carrier_ || !paid_carrier_->source ||
            binding.generation != input.key.anchor.catalogue ||
            binding.endpoint != input.key.anchor.endpoint)
            return Check::stale;
        auto const* current = &paid_carrier_->source->catalog;
        if (current->owner != binding.owner || current->generation != binding.generation ||
            current->endpoint != binding.endpoint || current->digest != binding.digest)
            return Check::stale;
        if (reminder::clock_now() >= input.expires_at)
            return Check::expired;
        auto observation = configure_cache_observed({});
        if (!observation.configuration.storage || !observation.paid_deadline)
            return Check::unavailable;
        auto* plan = std::get_if<keepalive::DeadlinePlan>(&*observation.paid_deadline);
        if (!plan) {
            auto refusal = std::get<keepalive::DeadlineRefusal>(*observation.paid_deadline);
            if (refusal == keepalive::DeadlineRefusal::unavailable ||
                refusal == keepalive::DeadlineRefusal::invalid)
                return Check::unavailable;
            if (refusal == keepalive::DeadlineRefusal::expired)
                return Check::expired;
            if (refusal == keepalive::DeadlineRefusal::stale ||
                refusal == keepalive::DeadlineRefusal::absent)
                return Check::stale;
            return Check::no_action;
        }
        if (plan->key != input.key || plan->expires_at != input.expires_at)
            return Check::stale;
        if (plan->action != keepalive::Decision::compact || !plan->renewals)
            return Check::no_action;
        const auto at = reminder::clock_now();
        if (at >= plan->expires_at)
            return Check::expired;
        if (at < plan->notice_at)
            return Check::not_due;
        return Check::ok;
    }
    bool hot_claim_matches(keepalive::DeadlineKey key) const noexcept {
        return paid_carrier_ && paid_carrier_->source && paid_carrier_->account == key.account &&
               paid_carrier_->token == key.carrier && paid_carrier_->epoch == key.anchor.epoch &&
               paid_carrier_->binding == key.anchor.binding &&
               paid_carrier_->source->turn == key.turn &&
               paid_carrier_->source->catalog.generation == key.anchor.catalogue &&
               paid_carrier_->source->catalog.endpoint == key.anchor.endpoint;
    }
    bool invalidate_hot_book(HostNumber number) {
        if (!hot_claim_ || hot_claim_->stream.value != number.value ||
            !hot_claim_matches(hot_claim_->permit.key))
            return true;
        return keepalive_account({keepalive::Action::clear}).code == keepalive::Code::ok;
    }
    bool retire_hot_claim(HostNumber number) {
        if (!hot_claim_ || hot_claim_->stream.value != number.value)
            return true;
        if (!invalidate_hot_book(number))
            return false;
        hot_claim_.reset();
        return true;
    }
    std::optional<Failure> authorize_hot_pull(HostNumber number) {
        if (!hot_claim_ || hot_claim_->stream.value != number.value)
            return {};
        auto refused = [] {
            return host_failure(FailureKind::closed, Extent::not_submitted,
                                "native paid compact claim no longer valid");
        };
        auto const* permit = &hot_claim_->permit;
        auto const* key = &permit->key;
        const auto now = reminder::clock_now();
        if (now >= permit->expires_at || !hot_claim_matches(*key) || pending_catalog_ ||
            pending_selection_ || !endpoint_configuration_.matches(paid_carrier_->source->catalog))
            return refused();
        // The Shape has consumed the physical carrier during its successful
        // opening. The Book claim remains ours until this exact first pull.
        // Re-read committed settings without requiring a new live carrier.
        auto configuration = configure_cache({});
        if (!configuration.storage || !configuration.current || !configuration.current->enabled ||
            configuration.current->mode != cache_configuration::Mode::keep_alive)
            return refused();
        auto observed = read_catalogue_reminder({key->anchor.catalogue, now});
        if (observed.code != HostCatalogCode::ok)
            return refused();
        auto estimate = reminder::plan_deadline(*configuration.current, observed.observation,
                                                observed.generation, now, reminder::clock_now());
        auto* plan = std::get_if<reminder::DeadlinePlan>(&estimate);
        if (!plan || plan->key != key->anchor)
            return refused();
        auto current =
            keepalive_account_.apply({keepalive::Action::valid, key->account, key->anchor.epoch,
                                      key->anchor.binding, reminder::clock_now()});
        if (!current.accepted || current.id != key->account ||
            current.expires != permit->expires_at ||
            !reminder::deadline_detail::at_least(std::to_string(current.target),
                                                 configuration.current->min_prefix_tokens))
            return refused();
        auto taken = keepalive_account({keepalive::Action::consume, key->account, key->anchor.epoch,
                                        key->anchor.binding, reminder::clock_now()});
        if (!taken.accepted || taken.id != key->account)
            return refused();
        hot_claim_.reset();
        return {};
    }
    HostCacheConfigurationObservation
    configure_cache_observed(cache_configuration::Command value) noexcept {
        auto configured = configure_cache(transfer::move(value));
        std::optional<HostCatalogueReminderReceipt> observed;
        std::optional<reminder::DeadlineResult> deadline;
        std::optional<keepalive::DeadlineResult> paid;
        if (configured.storage && configured.current) {
            const auto sampled = reminder::clock_now();
            const auto generation = endpoint_configuration_.generation();
            observed.emplace(read_catalogue_reminder({generation, sampled}));
            const auto now = reminder::clock_now();
            if (observed->code == HostCatalogCode::ok && observed->generation == generation)
                deadline.emplace(reminder::plan_deadline(*configured.current, observed->observation,
                                                         generation, sampled, now));
            if (configured.current->mode == cache_configuration::Mode::keep_alive)
                paid.emplace(
                    observed->code == HostCatalogCode::ok
                        ? observe_paid_deadline(*configured.current, deadline, now)
                        : keepalive::DeadlineResult(keepalive::DeadlineRefusal::unavailable));
        }
        return {transfer::move(configured), transfer::move(observed), transfer::move(deadline),
                transfer::move(paid)};
    }
    settings::SelectionReceipt selection_settings(settings::SelectionCommand value) noexcept {
        return selection_.apply(&settings_, transfer::move(value));
    }
    [[nodiscard]] std::optional<MountPin>
    bound_mount(replay::CatalogBinding binding) const noexcept {
        if (pending_catalog_)
            return {};
        return endpoint_configuration_.bound_mount(transfer::move(binding));
    }
    endpoints::Inventory read_endpoint_catalog(endpoints::Query value) noexcept {
        return settings_.catalog(value);
    }
    endpoints::DeclarationInventory read_endpoint_declarations(endpoints::Query value) noexcept {
        return endpoints::decode_declarations(settings_.catalog(value));
    }
    endpoints::RevisionInventory
    read_endpoint_catalog_revision(endpoints::RevisionQuery value) noexcept {
        return settings_.catalog_revision(transfer::move(value));
    }

    settings::EffortResolution resolve_configured_effort(settings::EffortQuery value) noexcept {
        return settings::resolve_effort(&settings_, transfer::move(value));
    }
    settings::EffortBatchResolution
    resolve_configured_effort_batch(settings::EffortBatchQuery value) noexcept {
        return settings::resolve_effort_batch(&settings_, transfer::move(value));
    }
    bool admit_generation_call(HostNumber id, std::string_view endpoint,
                               std::uint64_t generation) const noexcept {
        auto found = generation_calls_.find(id.value);
        return found != generation_calls_.end() && found->second.preparing() &&
               found->second.endpoint == endpoint && found->second.generation == generation;
    }
    bool can_prepare_generation_call(HostNumber id, std::string_view endpoint,
                                     std::uint64_t generation) const noexcept {
        return admit_generation_call(id, endpoint, generation) &&
               generation_calls_.find(id.value)->second.budget.get().unprepared();
    }
    bool seal_generation_budget(HostNumber id,
                                budget::PreparedGeneration const* prepared) noexcept {
        if (!id.value || !prepared->budget.count.plan.measured)
            return true;
        auto found = generation_calls_.find(id.value);
        if (found == generation_calls_.end() || !prepared->input || !prepared->input->recovery ||
            !prepared->input->recovery->facts)
            return false;
        auto const* policy = &prepared->budget.count.plan.policy;
        auto const* seed = &*prepared->input;
        if (!seed->catalog ||
            !can_prepare_generation_call(id, seed->endpoint, seed->catalog->generation) ||
            seed->recovery->facts->generation_call != id.value)
            return false;
        return found->second.budget.get().prepare(seed->right, seed->recovery->facts,
                                                  bool(policy->terms), policy->admission);
    }
    bool claim_generation_call(HostNumber id, std::string_view endpoint, std::uint64_t generation,
                               budget::RecoveryFactsRef exact) noexcept {
        if (!admit_generation_call(id, endpoint, generation))
            return false;
        auto* call = &generation_calls_.find(id.value)->second;
        if (!call->budget.get().ready(transfer::move(exact)))
            return false;
        if (!call->phase.dispatch<generation_call::Machine::Event::Start>())
            return false;
        call->root_effect.emplace<generation_call::OpeningCredit>();
        return true;
    }
    GenerationCallReceipt generation_call(GenerationCallCommand command) {
        using Code = GenerationCallCode;
        using Action = GenerationCallAction;
        using Event = generation_call::Machine::Event;
        return std::visit(
            [this](auto value) -> GenerationCallReceipt {
                using T = decltype(value);
                if constexpr (std::is_same_v<T, GenerationCallBegin>) {
                    auto generation = value.route.generation;
                    auto vision = value.route.requires_vision;
                    auto route = select_catalogue_route(std::exchange(value.route, {}));
                    if (route.code != HostCatalogCode::ok) {
                        auto accounting = usage_ledger_.apply(usage::FailedRequest{});
                        if (accounting.code != usage::Code::ok || !accounting.accepted)
                            return {Code::accounting};
                        return {route.code == HostCatalogCode::stale  ? Code::stale
                                : route.code == HostCatalogCode::busy ? Code::capacity
                                                                      : Code::invalid};
                    }
                    if (!route.endpoint)
                        return {Code::no_endpoint};
                    if (generation_calls_.size() >= capacity_ ||
                        next_generation_call_ == std::numeric_limits<std::uint64_t>::max())
                        return {Code::capacity};
                    auto id = HostNumber{next_generation_call_++};
                    auto endpoint = *std::exchange(route.endpoint, std::nullopt);
                    generation_calls_.emplace(
                        id.value, generation_call::Call{
                                      {}, endpoint, generation, value.permit_refresh, vision});
                    return {Code::ok, Action::admitted, id, transfer::move(endpoint)};
                } else {
                    auto found = generation_calls_.find(value.id.value);
                    if constexpr (std::is_same_v<T, GenerationCallRetire>) {
                        if (found == generation_calls_.end())
                            return {Code::ok, Action::retired};
                        if (found->second.busy())
                            return {Code::busy};
                        if (!found->second.phase.template dispatch<Event::Retire>())
                            return {Code::invalid};
                        generation_calls_.erase(found);
                        return {Code::ok, Action::retired};
                    } else {
                        if (found == generation_calls_.end())
                            return {Code::invalid};
                        auto* call = &found->second;
                        if constexpr (std::is_same_v<T, GenerationCallResume>) {
                            if (call->phase.state() !=
                                    generation_call::Machine::State::Refreshing ||
                                value.generation <= call->generation)
                                return {Code::stale};
                            auto route = select_catalogue_route(
                                {value.generation, call->endpoint, call->requires_vision});
                            if (route.code != HostCatalogCode::ok || !route.endpoint ||
                                *route.endpoint != call->endpoint)
                                return {Code::stale};
                            if (!call->phase.template dispatch<Event::Reopen>())
                                return {Code::invalid};
                            call->generation = value.generation;
                            call->budget.emplace(generation_call::BudgetGate{});
                            return {Code::ok, Action::admitted, value.id, call->endpoint};
                        } else {
                            if (call->busy())
                                return {Code::busy};
                            value.facts.limit =
                                1; // physical retries are already owned by ModelLogicalRetry
                            auto decision = retry::compile(value.facts);
                            auto endpoint = call->endpoint;
                            if (value.invocation_started && call->can_refresh() &&
                                decision.reason == retry::Reason::endpoint_spec_stale &&
                                !decision.provider_started) {
                                if (!call->phase.template dispatch<Event::Refresh>())
                                    return {Code::invalid};
                                return {Code::ok,        Action::refresh,
                                        value.id,        transfer::move(endpoint),
                                        decision.reason, false};
                            }
                            if (value.unaccounted_attempt && call->invoking()) {
                                if (value.unaccounted_attempt->endpoint != endpoint)
                                    return {Code::invalid};
                                auto attempt = usage_ledger_.apply(usage::FailedAttempt{
                                    *std::exchange(value.unaccounted_attempt, std::nullopt)});
                                if (attempt.code != usage::Code::ok || !attempt.accepted)
                                    return {Code::accounting};
                            }
                            auto accounting = usage_ledger_.apply(usage::FailedRequest{endpoint});
                            if (accounting.code != usage::Code::ok || !accounting.accepted)
                                return {Code::accounting};
                            if (!complete_generation_call(value.id))
                                return {Code::invalid};
                            return {Code::ok,
                                    Action::failed,
                                    {},
                                    transfer::move(endpoint),
                                    decision.reason,
                                    decision.provider_started};
                        }
                    }
                }
            },
            transfer::move(command));
    }
    usage::Reply apply_usage(usage::Command value) noexcept {
        return usage_ledger_.apply(transfer::move(value));
    }
    HostBindingPolicyReply binding_policy(HostBindingPolicyQuery value) noexcept {
        return registry_.describe_binding(std::exchange(value.image, {}),
                                          std::exchange(value.query, {}),
                                          std::exchange(value.expected_image, {}));
    }
    HostEndpointPolicyInventory read_endpoint_policies(HostEndpointPolicyQuery value) noexcept {
        auto declarations = read_endpoint_declarations(value.inventory);
        return compile_endpoint_policies(
            transfer::move(declarations), transfer::move(value), bool(secrets_),
            [this](HostBindingPolicyQuery query) {
                return typed_binding_policy(transfer::move(query));
            },
            [this](ColdImageArtifact shape, ColdImageArtifact strategy, BindingPolicyQuery facts) {
                return registry_.resolve_shape_strategy(
                    std::exchange(shape.path, {}), std::exchange(shape.identity, {}),
                    std::exchange(strategy.path, {}), std::exchange(strategy.identity, {}),
                    transfer::move(facts));
            });
    }
    std::variant<HostCatalogUpdate, HostEndpointPolicyInventory>
    compile_persisted(HostEndpointPolicyQuery query, std::uint64_t expected) {
        auto inventory = read_endpoint_policies(transfer::move(query));
        switch_evidence::Edges grants;
        if (!settings_.switch_edges(&inventory, &grants))
            return endpoint_policy::refuse(HostEndpointPolicyCode::storage, {},
                                           "model replay evidence could not be read");
        return compile_bound_catalogue(transfer::move(inventory), expected, transfer::move(grants));
    }
    HostTypedBindingPolicyReply typed_binding_policy(HostBindingPolicyQuery value) noexcept {
        auto shape = value.query.shape;
        return validate_binding_descriptor(binding_policy(transfer::move(value)),
                                           transfer::move(shape));
    }
    HostCacheLifetimeReply cache_lifetime(HostCacheLifetimeQuery value) noexcept {
        return registry_.describe_cache(std::exchange(value.image, {}),
                                        std::exchange(value.query, {}));
    }
    anchor::Reply cache_anchor(anchor::Query query) {
        return streams_->anchors.select(transfer::move(query), anchor::now());
    }
    reminder::Receipt cache_reminder(reminder::Command value) noexcept {
        return reminders_.apply(transfer::move(value));
    }
    keepalive::Receipt keepalive_account(keepalive::Command value) noexcept {
        auto action = value.action;
        auto id = value.id, token = value.carrier;
        bool linked =
            paid_carrier_ && paid_carrier_->account == id && paid_carrier_->token == token;
        if (action == keepalive::Action::capture) {
            if (token && !heartbeat_current({token}))
                return {keepalive::Code::invalid};
            auto epoch = value.epoch, binding = value.binding;
            auto receipt = keepalive_account_.apply(transfer::move(value));
            if (receipt.code == keepalive::Code::ok) {
                paid_carrier_.reset();
                if (receipt.accepted && token)
                    paid_carrier_.emplace(PaidCarrier{receipt.id, token, transfer::move(epoch),
                                                      transfer::move(binding)});
            }
            return receipt;
        }
        if (action == keepalive::Action::settle && linked && !heartbeat_current({token}))
            value.accepted = false;
        auto started = value.started;
        auto elapsed = std::max(0., value.now - value.started);
        auto receipt = keepalive_account_.apply(transfer::move(value));
        if ((action == keepalive::Action::clear && receipt.code == keepalive::Code::ok) ||
            (action == keepalive::Action::consume && receipt.accepted))
            paid_carrier_.reset();
        if (action == keepalive::Action::settle && linked && receipt.accepted) {
            auto at = anchor::now();
            auto duration = static_cast<anchor::Tick>(
                std::min<double>(elapsed * 1000., static_cast<double>(at)));
            streams_->anchors.renew(token, at - std::min(at, duration));
            if (paid_carrier_ && paid_carrier_->source) {
                auto renewed = reminders_.apply(
                    {reminder::Action::renew,
                     {"pal:resident", paid_carrier_->binding, paid_carrier_->epoch},
                     started});
                if (renewed.code != reminder::Code::ok)
                    std::fputs("native confirmed cache observer renewal refused\n", stderr);
            }
        }
        return receipt;
    }
    DelayOpened begin_delay(DelayMilliseconds value) {
        if (registry_.bind("").status().code != RegistryCode::missing)
            return {{PollCode::unavailable}};
        return delays_.begin(value, {});
    }
    DelayTaken take_delay(HostNumber id) noexcept {
        return delays_.take(id);
    }
    PollStatus cancel_delay(HostNumber id) noexcept {
        return delays_.cancel(id);
    }
    void collect() {
        (void)registry_.collect_retired();
        auto retired = pools_->idle();
    }
    CloseResult configure_secrets(security::SecretStoreSetup input) {
        if (secrets_)
            return secrets_->setup == input
                       ? CloseResult(Joined{})
                       : CloseResult(host_failure(FailureKind::invalid_request,
                                                  Extent::not_submitted,
                                                  "native secret store already configured"));
        if (registry_.bind("").status().code != RegistryCode::missing ||
            !mounts_.borrow_ro()->index.empty())
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native secret store must be configured before model publication");
        auto keys = security::SecretKeys::derive(input);
        if (auto* error = std::get_if<security::StoreFailure>(&keys))
            return host_failure(
                error->code == security::StoreCode::invalid ? FailureKind::invalid_request
                                                            : FailureKind::unavailable,
                Extent::not_submitted, "native secret store initialization refused");
        auto port = flux_foundry::make_lite_ptr<security::HostSecretPort>(
            loop_, input.root, std::get<security::SecretKeys>(transfer::move(keys)), capacity_);
        if (!port)
            return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                "native secret store allocation refused");
        secrets_.emplace(SecretBinding{transfer::move(input), transfer::move(port)});
        return Joined{};
    }
    std::variant<PoolDirectory::Pin, MountReply> pool_for(MountInput const* input) {
        auto found = pools_.borrow_ro()->find(input->scope, input->direct, input->ca);
        if (found.conflict)
            return MountReply{{RegistryCode::bind_refused}};
        if (found.value)
            return transfer::move(found).value;
        if (pools_.borrow_ro()->size() >= capacity_)
            return MountReply{{RegistryCode::capacity}};
        auto initialized = http::Pool::create(
            loop_, capacity_,
            input->ca.empty() ? std::nullopt : std::optional<std::string>(input->ca),
            input->direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment,
            model_entry_socket());
        if (!initialized)
            return MountReply{{RegistryCode::bind_refused}, initialized.status};
        auto transport = flux_foundry::make_lite_ptr<HostHttp>(transfer::move(initialized).pool);
        if (!transport)
            return MountReply{{RegistryCode::capacity}};
        pools_->record(input->scope, PoolBinding{input->direct, input->ca, transport});
        return transport;
    }
    MountReply mount(MountRequest request, std::optional<replay::CatalogBinding> catalog) {
        if (!request.valid())
            return {{RegistryCode::invalid_identity}};
        auto const* spec = &*request.spec();
        if (spec->scope.empty() || spec->endpoint_id.empty() || spec->model_id.empty() ||
            spec->shape.empty())
            return {{RegistryCode::invalid_identity}};
        if (catalog && (!catalog_current(catalog, spec->endpoint_id)))
            return {{RegistryCode::bind_refused}};
        if (catalog) {
            auto committed = endpoint_configuration_.bound_mount(*catalog);
            if (committed && !request.matches(*committed))
                return {{RegistryCode::bind_refused}};
        }
        auto known = mounts_.borrow_ro()->lookup(&request, &catalog, capacity_);
        if (known.same)
            return {registry_.bind(spec->endpoint_id).status(), {}};
        if (known.full)
            return {{RegistryCode::capacity}};
        auto stamp = transfer::move(request).retain();
        auto const* input = &*stamp.spec();
        auto parsed = ir::parse_json(input->options);
        if (auto* error = std::get_if<ir::Error>(&parsed)) {
            (void)error;
            return {{RegistryCode::bind_refused}};
        }
        auto options = std::get<ir::Json>(transfer::move(parsed));
        if (catalog) {
            auto admitted = endpoint_configuration_.replay_policy(
                {catalog->endpoint, catalog->digest, catalog->generation, {}});
            if (admitted.code != HostCatalogCode::ok || !admitted.pin)
                return {{RegistryCode::bind_refused}};
            auto const* policy = &*admitted.pin->policy();
            if (policy->target.endpoint != input->endpoint_id ||
                policy->target.model != input->model_id || policy->target.shape != input->shape ||
                !bind_catalogue_replay(&options, policy))
                return {{RegistryCode::bind_refused}};
        }
        auto acquired = pool_for(input);
        if (std::holds_alternative<MountReply>(acquired))
            return std::get<MountReply>(transfer::move(acquired));
        auto transport = std::get<0>(transfer::move(acquired));
        // The immutable configuration pin is also the exact idempotency stamp.
        // Only a changed binding copies provider configuration into a generation.
        MountIndex prepared;
        prepared.emplace(input->endpoint_id, Mounted{stamp, transfer::move(catalog)});
        EndpointConfig config{input->endpoint_id, input->model_id, input->base_url,
                              {input->shape},     input->headers,  transfer::move(options)};
        auto socket = flux_foundry::make_lite_ptr<HostWebSocket>(
            socket_pool_,
            input->direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment,
            input->ca.empty() ? std::nullopt : std::optional<std::string>(input->ca));
        auto status = registry_.publish_composed(
            std::filesystem::path(input->assembly_image), std::filesystem::path(input->image),
            std::filesystem::path(input->strategy_image), transfer::move(config),
            {IoPort<HttpIo>(transfer::move(transport)), IoPort<WebSocketIo>(transfer::move(socket)),
             IoPort<WireStorage>(storage_), secret_port()});
        if (status) {
            invalidate_keepalive_endpoint(input->endpoint_id);
            streams_->erase_anchor_endpoint(input->endpoint_id);
            mounts_->publish(transfer::move(prepared));
        }
        return {status, {}};
    }
    RegistryStatus retire(std::string endpoint) {
        auto status = registry_.retire(endpoint);
        if (status) {
            invalidate_keepalive_endpoint(endpoint);
            streams_->erase_anchor_endpoint(endpoint);
            mounts_->index.erase(endpoint);
            lefts_->erase_endpoint(&endpoint);
            budgets_->erase_endpoint(endpoint);
        }
        return status;
    }
    RegistryStatus retain(EndpointIds endpoints) {
        std::set<std::string, std::less<>> desired;
        for (auto endpoint = endpoints.values.begin(); endpoint != endpoints.values.end();
             ++endpoint)
            if (endpoint->empty() || !desired.insert(std::exchange(*endpoint, {})).second)
                return {RegistryCode::invalid_identity};
        auto removed = mounts_.borrow_ro()->removed(&desired);
        for (auto endpoint = removed.begin(); endpoint != removed.end(); ++endpoint) {
            auto status = retire(std::exchange(*endpoint, {}));
            if (!status)
                return status;
        }
        lefts_->retain(&desired);
        budgets_->retain(&desired);
        return {};
    }
    RegistryJoin shutdown() {
        if (paid_work_ || hot_claim_ || !delays_.empty() || !retries_.empty() ||
            !recovery_programs_.empty() || !compact_programs_.empty())
            return {{RegistryCode::bound_with_work}, false};
        abandon_keepalive();
        auto status = registry_.shutdown();
        if (status.joined && secrets_ && !secrets_->port->quiescent())
            return {{RegistryCode::bound_with_work}, false};
        if (status.status) {
            if (status.joined)
                shutdown_pools();
            else
                socket_pool_->shutdown();
            mounts_->index.clear();
            lefts_->clear();
            budgets_->clear();
            streams_->compacts.clear();
            streams_->anchors.clear();
        }
        return status;
    }
    LeftReceipt prepare_left(LeftUpdate input) {
        // Use the registry's generated admission authority; missing endpoint
        // can be mounted later, a draining/closed registry cannot accept L.
        auto admission = registry_.bind(input.base.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {LeftCode::stale, "native model registry not accepting left"};
        auto parsed = ir::parse_json(input.segment);
        if (std::holds_alternative<ir::Error>(parsed)) {
            auto error = std::get<ir::Error>(transfer::move(parsed));
            return {error.kind == ir::ErrorKind::limit ? LeftCode::limit : LeftCode::syntax,
                    error.diagnostic};
        }
        auto messages = replay::decode_message_slots(std::get<ir::Json>(transfer::move(parsed)),
                                                     std::exchange(input.message_slots, {}));
        if (std::holds_alternative<ir::Error>(messages)) {
            auto error = std::get<ir::Error>(transfer::move(messages));
            return {error.kind == ir::ErrorKind::limit ? LeftCode::limit : LeftCode::schema,
                    error.diagnostic};
        }
        return lefts_->update(std::exchange(input.base, {}), input.change,
                              std::get<ir::MessageBatch>(transfer::move(messages)));
    }
    LeftReceipt synchronize_left(LeftSync input) {
        auto admission = registry_.bind(input.base.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {LeftCode::stale, "native model registry not accepting left"};
        return lefts_->synchronize(transfer::move(input));
    }
    budget::Reply measure_budget(budget::Input input) {
        return measure_request(transfer::move(input), false, {}, false).reply;
    }
    budget::SwitchAssessmentReply measure_switch_advice(budget::SwitchAssessment input,
                                                        ir::RequestRef retained_history,
                                                        ir::RequestRef retained_fixed) {
        using namespace budget;
        auto unbound = [](BoundarySelection const* value) {
            auto* text = std::get_if<std::string>(value);
            return text && text->empty();
        };
        if (input.history.key.endpoint != input.fixed.key.endpoint ||
            input.history.key.endpoint.empty() || !input.history.key.scope.empty() ||
            !input.fixed.key.scope.empty() || !unbound(&input.history.boundary) ||
            !unbound(&input.fixed.boundary))
            return {Code::invalid, "invalid switch advice measurement scope"};
        input.history.key.scope.assign("pal:control:model-switch:history");
        input.fixed.key.scope.assign("pal:control:model-switch:fixed");
        std::optional<replay::PolicyPin> bound;
        if (auto guard = std::get_if<replay::GuardUse>(&input.history.replay_policy);
            guard && guard->pin.valid() && guard->pin.policy()->catalog)
            bound.emplace(guard->pin);
        auto history = measure_request(std::exchange(input.history, {}), false,
                                       transfer::move(retained_history), false)
                           .reply;
        if (!history) {
            if (history.code != Code::effort_binding && history.code != Code::window_origin &&
                history.code != Code::opaque_binding && history.code != Code::history_feature)
                return {history.code, history.diagnostic, SwitchStage::history};
            input.facts.incompatible = true;
        }
        auto fixed = measure_request(std::exchange(input.fixed, {}), false,
                                     transfer::move(retained_fixed), false)
                         .reply;
        if (!fixed)
            return {fixed.code, fixed.diagnostic, SwitchStage::fixed};
        input.facts.fixed_tokens = fixed.estimate;
        auto active = selection_.active();
        auto edge = active && bound ? bound->policy()->edge(*active) : nullptr;
        auto table = bound ? bound->policy()->switches : SwitchTable{};
        bool native = edge && edge->native_source && edge->compaction;
        bool verified = edge && (edge->history || (history.native_window && edge->compaction));
        auto advice = plan_switch(transfer::move(input).facts, table, verified, native);
        advice.cold_cache_possible = edge && edge->cold_cache;
        return {Code::ok,
                {},
                SwitchStage::none,
                advice,
                history.prepared_stable,
                fixed.prepared_stable};
    }
    budget::MeasuredRequest measure_request(budget::Input input, bool retain_usage,
                                            ir::RequestRef retained, bool retain_recovery) {
        std::optional<replay::CatalogBinding> catalogue;
        if (auto* guard = std::get_if<replay::GuardUse>(&input.replay_policy);
            guard && guard->pin.valid() && guard->pin.policy()->catalog)
            catalogue.emplace(*guard->pin.policy()->catalog);
        if (!catalog_current(catalogue, input.key.endpoint))
            return {budget::Code::stale_catalog, "native endpoint catalogue generation changed"};
        auto admission = registry_.bind(input.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {budget::Code::closed, "native model registry not accepting budget"};
        auto rules = retain_recovery && catalogue
                         ? endpoint_configuration_.recovery_rules(*catalogue)
                         : std::nullopt;
        auto result = budgets_->measure_request(transfer::move(input), retain_usage,
                                                transfer::move(retained), retain_recovery, rules);
        if (result.reply && catalogue)
            result.catalog.emplace(*transfer::move(catalogue));
        return result;
    }
    using BoundBudgetLimits = std::variant<budget::Limits, budget::Reply>;
    BoundBudgetLimits bind_budget_limits(budget::Limits limits,
                                         std::optional<replay::CatalogBinding> binding,
                                         ir::RequestRef request) const noexcept {
        if (!limits.catalogue_owned)
            return limits;
        if (!binding || !request)
            return budget::Reply{budget::Code::invalid,
                                 "catalogue budget requires an admitted request"};
        if (pending_catalog_ || !endpoint_configuration_.matches(*binding))
            return budget::Reply{budget::Code::stale_catalog,
                                 "native endpoint catalogue generation changed"};
        auto rules = endpoint_configuration_.budget_rules(*transfer::move(binding));
        if (!rules)
            return budget::Reply{budget::Code::invalid,
                                 "native endpoint catalogue omitted budget rules"};
        return budget::Limits{rules->window,
                              rules->max_input,
                              std::min<std::uint64_t>(request->policy.max_output_tokens, 65535),
                              limits.safety_margin,
                              rules->standard,
                              rules->watermark,
                              limits.verify,
                              rules->counter,
                              limits.compact};
    }
    budget::Reply remember_budget(budget::Remember input) {
        auto admission = registry_.bind(input.input.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {budget::Code::closed, "native model registry not accepting budget"};
        return budgets_->remember(transfer::move(input));
    }

  private:
    budget::TerminalUsageReceipt remember_terminal_usage(budget::UsagePrefix prefix,
                                                         ir::ResponseRef terminal) {
        if (!prefix)
            return {};
        if (!terminal || !prefix->catalogue)
            return {{budget::Code::invalid, "missing native terminal usage authority"}};
        auto const* response = &*terminal.get();
        auto const* usage = &response->usage;
        auto reported = [usage](std::string_view field, std::int64_t tokens) {
            return std::ranges::find(usage->reported_fields, field) !=
                       usage->reported_fields.end() ||
                   (usage->reported && usage->input_accounting == "unknown" &&
                    usage->reported_fields.empty() && tokens != 0);
        };
        if (response->provider_response_count != 1 || !usage->usage_anomaly.empty() ||
            (response->finish_reason != ir::Finish::stop &&
             response->finish_reason != ir::Finish::tool_calls &&
             response->finish_reason != ir::Finish::length) ||
            !reported("input_tokens", usage->input_tokens) ||
            !reported("output_tokens", usage->output_tokens))
            return {};
        if (usage->input_tokens < 0 || usage->output_tokens < 0)
            return {{budget::Code::limit, "native terminal usage outside token range"}};
        auto catalogue = *prefix->catalogue;
        if (!catalog_current(catalogue, prefix->key.endpoint))
            return {{budget::Code::stale_catalog, "native endpoint catalogue generation changed"}};
        auto tokens = static_cast<std::uint64_t>(usage->input_tokens) +
                      static_cast<std::uint64_t>(usage->output_tokens);
        auto result = remember_usage(
            {transfer::move(prefix),
             budget::BoundaryProfile{catalogue.generation, std::exchange(catalogue.digest, {})},
             {},
             tokens,
             transfer::move(terminal)});
        return {result, bool(result)};
    }

  public:
    budget::Reply remember_usage(budget::RememberUsage input) {
        if (!input.prefix)
            return {budget::Code::invalid, "missing measured usage prefix"};
        auto admission = registry_.bind(input.prefix->key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {budget::Code::closed, "native model registry not accepting budget"};
        return budgets_->remember_usage(transfer::move(input));
    }
    LeftReceipt forget_left(LeftAccess input) {
        return lefts_->forget(transfer::move(input));
    }
    std::variant<ir::RequestRef, Failure>
    decode_projection(std::string encoded, std::optional<LeftAccess> left_access,
                      ir::MessageBatch right, ir::ToolBatch tools, ir::FrozenInput input,
                      std::vector<replay::MessageSlot> slots,
                      std::optional<ir::ResolvedPolicy> policy, ir::ActiveInput active) {
        if (input && left_access)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "conflicting frozen prefixes");
        auto decoded = decode_host_request(transfer::move(encoded), transfer::move(right),
                                           transfer::move(tools), transfer::move(input),
                                           transfer::move(slots), policy, transfer::move(active));
        return bind_left(transfer::move(decoded), transfer::move(left_access));
    }
    std::variant<ir::RequestRef, Failure> bind_left(std::variant<ir::RequestRef, Failure> decoded,
                                                    std::optional<LeftAccess> left_access) {
        if (std::holds_alternative<Failure>(decoded))
            return std::get<Failure>(transfer::move(decoded));
        auto request = std::get<ir::RequestRef>(transfer::move(decoded));
        if (left_access && request->frozen_input)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "conflicting frozen prefixes");
        if (left_access) {
            if (request->logical_scope_id != left_access->key.scope)
                return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                    "native left scope mismatch");
            auto left = lefts_.borrow_ro()->resolve(*transfer::move(left_access), request->messages,
                                                    request->active_input);
            if (auto* failed = std::get_if<LeftReceipt>(&left)) {
                auto kind = failed->code == LeftCode::stale ? FailureKind::unavailable
                                                            : FailureKind::invalid_request;
                return host_failure(kind, Extent::not_submitted, std::string(failed->diagnostic));
            }
            auto split = request->projected(request->messages,
                                            std::get<ir::FrozenLeftRef>(transfer::move(left)),
                                            request->frozen_input, request->active_input);
            auto sealed = ir::NativeValues::seal_request(transfer::move(split));
            if (std::holds_alternative<ir::Error>(sealed))
                return request_failure(std::get<ir::Error>(transfer::move(sealed)));
            return std::get<ir::RequestRef>(transfer::move(sealed));
        }
        return request;
    }
    template <class Done> void recover_transform(HostRecoveryTransform input, Done done) {
        if (input.binding && (!input.binding->belongs(recovery_owner_, input.endpoint) ||
                              !input.binding->begin_transform(
                                  lease::access::make_ro(std::as_const(input.command))))) {
            done(Observed(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                       "foreign native recovery binding")));
            return;
        }
        auto service = input.binding ? input.binding->service()
                                     : registry_.bind(std::exchange(input.endpoint, {}));
        if (!service) {
            if (input.binding && !input.binding->finish_transform({}))
                host_invariant("native recovery transform admission lost authority");
            done(Observed(host_failure(FailureKind::closed, Extent::not_submitted,
                                       "native recovery binding is unavailable")));
            return;
        }
        auto operation = input.binding
                             ? service.continue_recovery_transform(std::exchange(input.command, {}))
                             : service.recover_transform(std::exchange(input.command, {}));
        invoke(transfer::move(operation), Extent::not_submitted,
               ff_static::bind_once(
                   [binding = transfer::move(input).binding](auto done,
                                                             RecoveryResult value) noexcept {
                       if (std::holds_alternative<Failure>(value)) {
                           if (binding && !binding->finish_transform({}))
                               host_invariant("native recovery transform refusal lost authority");
                           done(Observed(std::get<Failure>(transfer::move(value))));
                       } else {
                           auto completed = std::get<Completed>(transfer::move(value));
                           if (binding && !binding->finish_transform(completed.response))
                               host_invariant("native recovery transform result lost authority");
                           done(Observed(HostObservation(transfer::move(completed))));
                       }
                   },
                   transfer::move(done)));
    }
    static HostRecoveryBudgetOpening recovery_budget_opening(recovery::BudgetResult value) {
        return std::visit(
            [](auto item) -> HostRecoveryBudgetOpening { return transfer::move(item); },
            transfer::move(value));
    }
    template <class Done> void prepare_recovery_budget(HostRecoveryBudgetProbe input, Done done) {
        auto binding = std::exchange(input.binding, {});
        if (!binding || !input.timeout_ms ||
            !binding->belongs(recovery_owner_, binding->endpoint())) {
            done(HostRecoveryBudgetOpening(host_failure(FailureKind::invalid_request,
                                                        Extent::not_submitted,
                                                        "invalid native recovery budget binding")));
            return;
        }
        auto prepared = binding->prepare_budget(input.ticket, input.attempt, input.upper,
                                                std::exchange(input.previous, {}));
        if (std::holds_alternative<Failure>(prepared)) {
            done(HostRecoveryBudgetOpening(std::get<Failure>(transfer::move(prepared))));
            return;
        }
        auto ticket = input.ticket;
        if (!binding->budget_terms(ticket)) {
            done(recovery_budget_opening(binding->settle_budget(ticket, false)));
            return;
        }
        auto request = binding->budget_request(ticket);
        auto service = binding->service();
        auto number = streams_->prepare(service, input.poll, RecoveryCountBinding{binding, ticket});
        if (!number) {
            if (!binding->budget_failed(ticket, host_failure(FailureKind::unavailable,
                                                             Extent::not_submitted,
                                                             "native recovery count capacity")) ||
                !binding->budget_joined(ticket))
                host_invariant("native recovery count admission lost ticket");
            done(recovery_budget_opening(binding->settle_budget(ticket, false)));
            return;
        }
        bool split = request->has_prefix();
        auto operation =
            service.continue_recovery_count({transfer::move(request), AuxKind::count,
                                             CountMode::generation, 0, input.timeout_ms, split});
        invoke(transfer::move(operation), Extent::not_submitted,
               ff_static::bind_once(
                   [this, number = *number, binding = transfer::move(binding),
                    ticket](auto done, AuxPrepareResult result) noexcept {
                       if (auto* opened = std::get_if<StreamOpened>(&result)) {
                           streams_->publish(number, opened->id, false);
                           done(HostRecoveryBudgetOpening(HostOpened{
                               number, opened->wire_bytes, -1, {}, opened->compact_marker_count}));
                           return;
                       }
                       if (auto* counted = std::get_if<Counted>(&result)) {
                           if (!binding->budget_report(ticket, counted->input_tokens))
                               host_invariant("native recovery immediate count lost ticket");
                       } else if (std::holds_alternative<Failure>(result)) {
                           if (!binding->budget_failed(ticket,
                                                       std::get<Failure>(transfer::move(result))))
                               host_invariant("native recovery immediate refusal lost ticket");
                       } else {
                           if (!binding->budget_failed(
                                   ticket, host_failure(FailureKind::protocol, Extent::unknown,
                                                        "unexpected recovery count evidence")))
                               host_invariant("native recovery count protocol lost ticket");
                       }
                       streams_->refuse(number);
                       done(recovery_budget_opening(binding->settle_budget(ticket, false)));
                   },
                   transfer::move(done)));
    }
    recovery::BudgetResult finish_recovery_budget(HostRecoveryBudgetFinish input) {
        if (!input.binding || !input.binding->belongs(recovery_owner_, input.binding->endpoint()))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native recovery budget settlement");
        return input.binding->settle_budget(input.ticket, input.cancelled);
    }

  private:
    std::optional<Failure> account_joined_generation(RecoveryBindingRef binding,
                                                     ir::ResponseRef response,
                                                     std::vector<std::string> attempts) {
        if (!response || response->finish_reason == ir::Finish::error)
            return host_failure(FailureKind::protocol, Extent::submitted,
                                "native logical generation is not successful");
        auto const* v = &response->usage;
        usage::Facts facts{v->input_tokens,
                           v->uncached_input_tokens,
                           v->cached_input_tokens,
                           v->cache_write_input_tokens,
                           v->output_tokens,
                           v->reasoning_tokens,
                           v->reasoning_tokens_reported,
                           v->cost,
                           v->reported,
                           v->input_accounting == "unknown",
                           v->usage_anomaly,
                           v->reported_fields};
        auto result = usage_ledger_.finish_joined(
            std::string(binding->endpoint()), binding->catalogue_model(), transfer::move(facts),
            response->provider_response_count, transfer::move(attempts));
        if (result.code != usage::Code::ok || !result.accepted) {
            auto diagnostic =
                result.code == usage::Code::unavailable ? "native logical usage ledger unavailable"
                : result.code == usage::Code::overflow  ? "native logical usage overflow"
                                                        : "native logical usage receipts refused";
            return host_failure(FailureKind::unavailable, Extent::submitted, diagnostic);
        }
        return {};
    }
    std::optional<Failure> account_recovery_terminal(HostNumber id) {
        auto* program = recovery_program(id);
        if (!program->generation_call.value)
            return {};
        if (!matches_generation_call(program->generation_call, program->binding))
            return host_failure(FailureKind::invalid_request, Extent::submitted,
                                "native logical generation call changed");
        auto failure =
            account_joined_generation(program->binding, program->transaction.current_response(),
                                      program->transaction.current_attempt_ids());
        if (!failure) {
            release_generation_recovery(program->generation_call, id);
            if (!complete_generation_call(program->generation_call))
                host_invariant("native logical generation call already closed");
        }
        return failure;
    }

  public:
    HostGenerationSettlement finish_catalogue_generation(HostRecoveryProgramStart input) {
        auto binding = input.binding;
        if (!binding || !binding->catalogue_owned() ||
            !binding->belongs(recovery_owner_, binding->endpoint()) ||
            !binding->root_matches(input.first.response) || !input.first.response)
            return host_failure(FailureKind::invalid_request, Extent::unknown,
                                "invalid native joined generation terminal");
        if (!matches_generation_call(input.generation_call, binding) ||
            generation_calls_.find(input.generation_call.value)->second.busy())
            return host_failure(FailureKind::invalid_request, Extent::submitted,
                                "native logical generation call changed");
        auto reason = input.first.response->finish_reason;
        if (reason != ir::Finish::length) {
            if (reason != ir::Finish::error) {
                if (auto failure = account_joined_generation(
                        binding, input.first.response, {input.first.response->message.message_id}))
                    return *failure;
                if (!complete_generation_call(input.generation_call))
                    return host_failure(FailureKind::invalid_request, Extent::submitted,
                                        "native logical generation call already closed");
            }
            return HostGenerationSettled{
                reason != ir::Finish::error,
                remember_terminal_usage(binding->usage_prefix(), input.first.response)};
        }
        auto call = input.generation_call;
        auto started = start_recovery_program_impl(transfer::move(input), call);
        if (auto* error = std::get_if<Failure>(&started)) {
            error->extent = Extent::submitted;
            return std::get<Failure>(transfer::move(started));
        }
        return std::get<HostNumber>(started);
    }
    HostRecoveryProgramStarted start_recovery_program(HostRecoveryProgramStart input) {
        return start_recovery_program_impl(transfer::move(input), {});
    }

  private:
    HostRecoveryProgramStarted start_recovery_program_impl(HostRecoveryProgramStart input,
                                                           HostNumber call) {
        auto binding = std::exchange(input.binding, {});
        if (!binding || !binding->belongs(recovery_owner_, binding->endpoint()) ||
            !binding->root_matches(input.first.response) || !binding->has_budget())
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native recovery program binding");
        auto policy =
            binding->policy(recovery_policy::Intent{input.explicit_present, input.explicit_truthy,
                                                    input.explicit_true, input.authorized_ceiling});
        if (!policy)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native recovery program has no catalogue policy");
        if (recovery_programs_.size() >= capacity_ ||
            next_recovery_program_ == std::numeric_limits<std::uint64_t>::max())
            return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                "native recovery program capacity");
        auto id = next_recovery_program_++;
        if (call.value)
            input.first.attempt_ids.assign(1, input.first.response->message.message_id);
        auto value = std::make_unique<RecoveryProgram>(
            transfer::move(binding), *policy, std::exchange(input.first, {}), input.discard, call);
        if (value->transaction.step().action == recovery::Action::aborted)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native recovery program policy");
        recovery_programs_.emplace(id, transfer::move(value));
        if (call.value)
            generation_calls_.find(call.value)->second.recovery.value = id;
        return HostNumber{id};
    }

  public:
    HostRecoveryProgramStarted abort_recovery_program(HostNumber id) noexcept {
        auto* program = recovery_program(id);
        if (program && (program->busy || program->binding->physical_effect_open()))
            return host_failure(FailureKind::unavailable, Extent::unknown,
                                "native recovery program has an unjoined physical effect");
        if (program) {
            (void)program->transaction.abort(program->transaction.step().ticket);
            release_generation_recovery(program->generation_call, id);
        }
        recovery_programs_.erase(id.value);
        return id;
    }
    void fail_recovery_program(HostNumber id, Failure failure, RecoveryDone done) {
        if (auto* program = recovery_program(id)) {
            (void)program->transaction.abort(program->transaction.step().ticket);
            release_generation_recovery(program->generation_call, id);
        }
        recovery_programs_.erase(id.value);
        done(transfer::move(failure));
    }
    void publish_recovery_budget(HostNumber id, std::uint32_t timeout, bool poll,
                                 recovery::BudgetReceipt receipt, RecoveryDone done) {
        using recovery::Action;
        auto* program = recovery_program(id);
        auto step = program->transaction.step();
        if (receipt.ticket != step.ticket || (step.action != Action::probe_escalation &&
                                              step.action != Action::probe_continuation)) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "native recovery budget ticket changed"),
                                  transfer::move(done));
            return;
        }
        auto next = program->transaction.budget(receipt.ticket, receipt.admitted);
        if (receipt.admitted) {
            if ((next.action != Action::submit_escalation &&
                 next.action != Action::submit_continuation) ||
                (next.action == Action::submit_continuation &&
                 (receipt.instruction_id.empty() || !program->transformed))) {
                fail_recovery_program(id,
                                      host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "native recovery budget omitted candidate"),
                                      transfer::move(done));
                return;
            }
            program->busy = false;
            done(HostRecoveryProposed{{program->issuer.issue(), next.ticket, next.attempt,
                                       next.upper, program->transaction.current_response()},
                                      transfer::move(receipt).instruction_id,
                                      std::exchange(program->transformed, {})});
            return;
        }
        defer(ff_static::bind_once(
            [this, id, timeout, poll](auto done) noexcept {
                drive_recovery_program(id, timeout, poll, std::exchange(*done, {}));
            },
            std::make_unique<RecoveryDone>(transfer::move(done))));
    }
    void drive_recovery_program(HostNumber id, std::uint32_t timeout, bool poll,
                                RecoveryDone done) {
        using recovery::Action;
        auto* program = recovery_program(id);
        auto step = program->transaction.step();
        if (step.action == Action::original || step.action == Action::complete) {
            if (auto failure = account_recovery_terminal(id)) {
                fail_recovery_program(id, *transfer::move(failure), transfer::move(done));
                return;
            }
            auto result = HostRecoveryFinished{
                std::exchange(program->transformed, {}),
                0,
                false,
                0,
                0,
                remember_terminal_usage(program->binding->usage_prefix(),
                                        program->transaction.current_response())};
            recovery_programs_.erase(id.value);
            done(transfer::move(result));
            return;
        }
        if (step.action == Action::probe_escalation || step.action == Action::probe_continuation) {
            prepare_recovery_budget(
                {program->binding, step.ticket, step.attempt, step.upper,
                 program->transaction.current_response(), timeout, poll},
                ff_static::bind_once(
                    [this, id, timeout, poll](auto done, HostRecoveryBudgetOpening result) {
                        if (std::holds_alternative<Failure>(result)) {
                            fail_recovery_program(id, std::get<Failure>(transfer::move(result)),
                                                  transfer::move(done));
                        } else if (std::holds_alternative<HostOpened>(result)) {
                            auto* program = recovery_program(id);
                            program->busy = false;
                            done(std::get<HostOpened>(transfer::move(result)));
                        } else
                            publish_recovery_budget(
                                id, timeout, poll,
                                std::get<recovery::BudgetReceipt>(transfer::move(result)),
                                transfer::move(done));
                    },
                    transfer::move(done)));
            return;
        }
        const bool sanitize =
            step.action == Action::sanitize_only || step.action == Action::sanitize_fragment;
        const bool merge = step.action == Action::merge_success ||
                           step.action == Action::merge_committed ||
                           step.action == Action::merge_exhausted;
        if (!sanitize && !merge) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "native recovery program refused effect"),
                                  transfer::move(done));
            return;
        }
        auto command = program->transaction.transform(step.ticket);
        if (!command) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "native recovery transform omitted command"),
                                  transfer::move(done));
            return;
        }
        recover_transform(
            {std::string(program->binding->endpoint()), *transfer::move(command), program->binding},
            ff_static::bind_once(
                [this, id, timeout, poll, step, sanitize](auto done, Observed result) {
                    auto observation = transfer::move(result).raw();
                    if (auto* failure = std::get_if<Failure>(&observation.value)) {
                        fail_recovery_program(id, std::exchange(*failure, {}),
                                              transfer::move(done));
                        return;
                    }
                    auto* completed = std::get_if<Completed>(&observation.value);
                    if (!completed || !completed->response) {
                        fail_recovery_program(
                            id,
                            host_failure(FailureKind::protocol, Extent::not_submitted,
                                         "native recovery transform omitted response"),
                            transfer::move(done));
                        return;
                    }
                    auto* program = recovery_program(id);
                    RecoveryFragment fragment{completed->response,
                                              completed->response->attempt_ids};
                    auto next =
                        sanitize
                            ? program->transaction.sanitized(step.ticket, transfer::move(fragment))
                            : program->transaction.merged(step.ticket, transfer::move(fragment));
                    if (next.action == Action::invalid) {
                        fail_recovery_program(
                            id,
                            host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                         "native recovery transform receipt refused"),
                            transfer::move(done));
                        return;
                    }
                    if (!sanitize) {
                        if (auto failure = account_recovery_terminal(id)) {
                            fail_recovery_program(id, *transfer::move(failure),
                                                  transfer::move(done));
                            return;
                        }
                        auto event = step.action == Action::merge_success     ? 1
                                     : step.action == Action::merge_exhausted ? 2
                                                                              : 0;
                        auto finished = HostRecoveryFinished{
                            std::exchange(*completed, {}),
                            static_cast<std::uint8_t>(event),
                            program->transaction.escalated() && step.attempt == 0,
                            step.attempt,
                            step.upper,
                            remember_terminal_usage(program->binding->usage_prefix(),
                                                    program->transaction.current_response())};
                        recovery_programs_.erase(id.value);
                        done(transfer::move(finished));
                        return;
                    }
                    program->transformed.emplace(std::exchange(*completed, {}));
                    defer(ff_static::bind_once(
                        [this, id, timeout, poll](auto done) noexcept {
                            drive_recovery_program(id, timeout, poll, std::exchange(*done, {}));
                        },
                        std::make_unique<RecoveryDone>(transfer::move(done))));
                },
                transfer::move(done)));
    }
    void advance_recovery_program(HostRecoveryProgramAdvance input, RecoveryDone done) {
        auto id = input.id;
        auto* program = recovery_program(id);
        if (!program || program->busy || !input.timeout_ms) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "invalid native recovery program credit"));
            return;
        }
        if (program->binding->physical_effect_open()) {
            done(host_failure(FailureKind::unavailable, Extent::unknown,
                              "native recovery physical effect not joined"));
            return;
        }
        program->busy = true;
        auto step = program->transaction.step();
        if (input.cancelled) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::closed, Extent::not_submitted,
                                               "native recovery cancelled"),
                                  transfer::move(done));
            return;
        }
        if (program->binding->pending_probe(step.ticket)) {
            if (input.submitted) {
                fail_recovery_program(id,
                                      host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "unexpected native recovery count receipt"),
                                      transfer::move(done));
                return;
            }
            auto result = finish_recovery_budget({program->binding, step.ticket, false});
            if (std::holds_alternative<Failure>(result))
                fail_recovery_program(id, std::get<Failure>(transfer::move(result)),
                                      transfer::move(done));
            else
                publish_recovery_budget(id, input.timeout_ms, input.poll,
                                        std::get<recovery::BudgetReceipt>(transfer::move(result)),
                                        transfer::move(done));
            return;
        }
        if (step.action == recovery::Action::submit_escalation ||
            step.action == recovery::Action::submit_continuation) {
            if (input.submitted && input.submitted->response && program->generation_call.value)
                input.submitted->attempt_ids.assign(1,
                                                    input.submitted->response->message.message_id);
            if (!input.submitted ||
                !program->binding->settled_generation(step.ticket, input.submitted->response) ||
                program->transaction
                        .accepted(step.ticket, *std::exchange(input.submitted, std::nullopt))
                        .action == recovery::Action::invalid) {
                fail_recovery_program(id,
                                      host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "native recovery submission receipt refused"),
                                      transfer::move(done));
                return;
            }
        } else if (input.submitted) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "unexpected native recovery submission receipt"),
                                  transfer::move(done));
            return;
        }
        drive_recovery_program(id, input.timeout_ms, input.poll, transfer::move(done));
    }
    template <class Done> void generate_recovery(HostRecoveryGenerate input, Done done) {
        auto binding = input.permit.binding;
        if (!binding || !input.timeout_ms || input.response_id.empty() ||
            !binding->belongs(recovery_owner_, binding->endpoint())) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid native recovery request authority")));
            return;
        }
        auto candidate = binding->candidate(input.permit.ticket, input.permit.attempt,
                                            input.permit.upper, input.permit.previous);
        if (auto* error = std::get_if<ir::Error>(&candidate)) {
            done(HostGenerateResult(request_failure(*error)));
            return;
        }
        auto prepared = std::get<recovery::Candidate>(transfer::move(candidate));
        RecoveryProjectionFacts facts{
            0,
            static_cast<std::uint64_t>(prepared.request->messages->size()),
            registry_.bind(std::string(binding->endpoint())).same_generation(binding->service()),
            {}};
        if (prepared.request->left)
            facts.left = static_cast<std::uint64_t>(prepared.request->left->message_count());
        if ((prepared.request->frozen_input &&
             !budget::add(&facts.right, prepared.request->frozen_input->count)) ||
            (prepared.request->active_input &&
             !budget::add(&facts.right, prepared.request->active_input->count))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native recovery projection count overflow")));
            return;
        }
        if (facts.left && facts.active_generation) {
            if (auto access = binding->original_left()) {
                auto current = lefts_.borrow_ro()->resolve(*access, prepared.request->messages,
                                                           prepared.request->active_input);
                if (auto* left = std::get_if<ir::FrozenLeftRef>(&current);
                    left && *left == prepared.request->left)
                    facts.left_access.emplace(*transfer::move(access));
            }
        }
        HostGenerate command{{std::string(binding->endpoint()), {}, input.timeout_ms},
                             std::exchange(input.response_id, {}),
                             input.stream,
                             {},
                             {},
                             input.poll,
                             {},
                             std::exchange(input.cache_scope, {}),
                             std::exchange(input.context, {})};
        command.recovery.continuation.emplace(transfer::move(input).permit);
        generate(transfer::move(command),
                 ff_static::bind_once(
                     [](auto done, auto facts, HostGenerateResult result) noexcept {
                         if (auto* opened = std::get_if<HostOpened>(&result))
                             opened->recovery_projection.emplace(transfer::move(facts));
                         done(transfer::move(result));
                     },
                     transfer::move(done), transfer::move(facts)),
                 transfer::move(prepared).request, {}, {}, {});
    }
    template <class Done>
    void generate_retained_with_call(HostGenerate input, Done done, ir::RequestRef right,
                                     std::optional<std::uint64_t> reminder_estimate,
                                     std::string human_turn,
                                     std::optional<budget::PaidHotCompact> hot) {
        auto call = HostNumber{input.recovery_budget && input.recovery_budget->facts
                                   ? input.recovery_budget->facts->generation_call
                                   : 0};
        if (call.value &&
            (!input.recovery.capture || !input.catalog ||
             !claim_generation_call(call, input.input.endpoint, input.catalog->generation,
                                    input.recovery_budget->facts))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native generation call admission changed")));
            return;
        }
        generate(transfer::move(input),
                 ff_static::bind_once(
                     [this, call](auto done, HostGenerateResult result) {
                         if (call.value)
                             settle_generation_opening(call, &result);
                         done(transfer::move(result));
                     },
                     transfer::move(done)),
                 transfer::move(right), reminder_estimate, transfer::move(human_turn),
                 transfer::move(hot));
    }
    template <class Done>
    void generate(HostGenerate input, Done done, ir::RequestRef retained,
                  std::optional<std::uint64_t> reminder_estimate, std::string human_turn,
                  std::optional<budget::PaidHotCompact> hot) {
        std::optional<HumanUsageEvidence> human;
        if (input.accounting == GenerationAccounting::human) {
            auto identity = input.catalog ? human_identity(*input.catalog) : std::nullopt;
            const bool valid_tools = valid_human_tools(
                retained, input.context.purpose == GenerationPurpose::conversation ||
                              input.context.purpose == GenerationPurpose::side_question ||
                              input.context.purpose == GenerationPurpose::semantic_compaction);
            if (!identity || identity->endpoint != input.input.endpoint || !valid_tools ||
                input.retry.limit != 1 || input.recovery.capture || input.recovery.continuation ||
                input.cache_scope) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "invalid human accounting admission")));
                return;
            }
            human.emplace(HumanUsageEvidence{*transfer::move(identity)});
            if (reminder_estimate && input.context.purpose == GenerationPurpose::conversation &&
                retained->logical_scope_id == "pal:resident" && input.catalog) {
                if (auto source = endpoint_configuration_.reminder_source(*input.catalog)) {
                    if (source->cache_turn_plan && !human_turn.empty()) {
                        human->capture_requested = source->paid_carrier_capture;
                        human->cache_turn.assign(human_turn);
                        input.cache_scope.emplace(HostCacheScope{
                            human_turn, transfer::move(human_turn), human->capture_requested});
                    }
                    human->reminder.emplace(reminder::Capture{*transfer::move(source),
                                                              input.response_id, *reminder_estimate,
                                                              reminder::clock_now()});
                }
            }
        }
        if (hot) {
            if (!human || !input.catalog || !retained ||
                retained->logical_scope_id != "pal:resident" ||
                input.context.purpose != GenerationPurpose::semantic_compaction ||
                input.cache_scope || input.stream || input.poll ||
                check_hot_compact(*hot, *input.catalog) != budget::PaidHotCompactCheck::ok) {
                done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                     "native paid compact admission changed")));
                return;
            }
            auto turn = "hot-compact:" + input.response_id;
            human->cache_turn.assign(turn);
            human->compact_retirement.emplace(RetireCacheTurn{turn});
            input.cache_scope.emplace(
                HostCacheScope{turn, transfer::move(turn), true, HostNumber{hot->key.carrier}});
        }
        if (!input.retry.limit || input.retry.entropy > 1000000 ||
            (input.retry.limit > 1 && (!input.poll || !input.expected_wire.empty() ||
                                       (input.cache_scope && input.cache_scope->compact_token)))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid logical retry admission")));
            return;
        }
        if (input.cache_scope && input.cache_scope->anchor_context &&
            !input.cache_scope->anchor_context->provider_scope &&
            (input.cache_scope->keepalive_requested || input.cache_scope->compact_token)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native carrier requires provider cache scope")));
            return;
        }
        if (input.cache_scope && cache_turn_closed(input.cache_scope->turn)) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native cache turn retired")));
            return;
        }
        auto continuation = input.recovery.continuation;
        if (continuation &&
            (!continuation->binding ||
             !continuation->binding->belongs(recovery_owner_, input.input.endpoint) ||
             !continuation->ticket || !continuation->upper ||
             !continuation->binding->can_start(continuation->ticket, continuation->previous) ||
             input.retry.limit != 1 || input.recovery.capture || !input.expected_wire.empty() ||
             (input.cache_scope && input.cache_scope->compact_token))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid native recovery continuation")));
            return;
        }
        // Mount and pin the resulting generation in one FF owner command.
        // Neither a replacement nor a credential change can enter this window.
        if (input.mount && !continuation) {
            if (input.mount->endpoint() != input.input.endpoint) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
                return;
            }
            auto mounted = mount(*std::exchange(input.mount, std::nullopt), input.catalog);
            if (!mounted.status || !mounted.pool) {
                done(HostGenerateResult(transfer::move(mounted)));
                return;
            }
        }
        if (input.left && input.left->key.endpoint != input.input.endpoint) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native left endpoint mismatch")));
            return;
        }
        auto endpoint = input.input.endpoint;
        auto service = continuation ? continuation->binding->service()
                                    : registry_.bind(std::exchange(input.input.endpoint, {}));
        if (!service) {
            done(HostGenerateResult(host_failure(FailureKind::closed)));
            return;
        }
        auto recovery_left = input.recovery.capture ? input.left : std::nullopt;
        auto capture_left = continuation ? continuation->binding->original_left() : input.left;
        auto decoded = retained ? bind_left(transfer::move(retained), std::exchange(input.left, {}))
                                : decode_projection(std::exchange(input.input.request, {}),
                                                    std::exchange(input.left, {}),
                                                    std::exchange(input.input.right_batch, {}),
                                                    std::exchange(input.input.frozen_tools, {}),
                                                    std::exchange(input.input.frozen_input, {}),
                                                    std::exchange(input.input.message_slots, {}),
                                                    input.input.resolved_policy,
                                                    std::exchange(input.input.active_input, {}));
        if (std::holds_alternative<Failure>(decoded)) {
            done(HostGenerateResult(std::get<Failure>(transfer::move(decoded))));
            return;
        }
        auto request = std::get<ir::RequestRef>(transfer::move(decoded));
        if (continuation &&
            (request->policy.max_output_tokens != continuation->upper ||
             !continuation->binding->owns_candidate(continuation->ticket, request))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native recovery output reservation changed")));
            return;
        }
        std::optional<ir::Json> expected;
        if (!input.expected_wire.empty()) {
            auto parsed = ir::parse_json(input.expected_wire);
            if (auto* error = std::get_if<ir::Error>(&parsed)) {
                done(HostGenerateResult(request_failure(*error)));
                return;
            }
            auto value = std::get<ir::Json>(transfer::move(parsed));
            if (!value.is_object()) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
                return;
            }
            expected.emplace(transfer::move(value));
        }
        if (!input.input.timeout_ms || input.response_id.empty()) {
            done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
            return;
        }
        bool capture = input.cache_scope && input.cache_scope->keepalive_requested &&
                       request->logical_scope_id == "pal:resident" &&
                       (!continuation || registry_.bind(endpoint).same_generation(service));
        auto claim = input.cache_scope ? input.cache_scope->compact_token : std::nullopt;
        if (claim && !capture) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native compact claim requires resident capture")));
            return;
        }
        std::optional<anchor::Candidate> anchor_candidate;
        if (input.cache_scope && input.cache_scope->anchor_context) {
            anchor_candidate.emplace(
                anchor::Candidate{endpoint, input.cache_scope->turn, request,
                                  *std::exchange(input.cache_scope->anchor_context, std::nullopt)});
            if (!registry_.bind(endpoint).same_generation(service))
                anchor_candidate->context.transient = true;
        }
        std::optional<GenerationCacheScope> scope;
        // A local anchor alone does not authorize provider cache state. Its
        // context has already transferred to the pending candidate above.
        if (input.cache_scope && (!anchor_candidate || anchor_candidate->context.provider_scope))
            scope.emplace(GenerationCacheScope{std::exchange(input.cache_scope->turn, {}),
                                               std::exchange(input.cache_scope->frontier_turn, {}),
                                               input.cache_scope->keepalive_requested});
        Generate command{transfer::move(request),
                         std::exchange(input.response_id, {}),
                         input.stream,
                         input.input.timeout_ms,
                         transfer::move(expected),
                         transfer::move(scope),
                         std::exchange(input.context, {})};
        const bool ordinary_human = human &&
                                    command.context.purpose == GenerationPurpose::conversation &&
                                    command.request->logical_scope_id == "pal:resident";
        HostStreams::Generation stream{
            .cache_turn = command.cache_scope ? command.cache_scope->turn
                          : anchor_candidate  ? anchor_candidate->turn
                                              : std::string{},
            .capture_endpoint = capture ? endpoint : std::string{},
            .recovery_endpoint = input.recovery.capture ? endpoint : std::string{},
            .origin = input.recovery.capture ? std::optional<Generate>{command} : std::nullopt,
            .continuation = transfer::move(continuation),
            .recovery_seed =
                input.recovery.capture ? std::exchange(input.recovery_budget, {}) : std::nullopt,
            .recovery_left = transfer::move(recovery_left),
            .capture_left = capture ? std::exchange(capture_left, {}) : std::nullopt,
            .candidate = transfer::move(anchor_candidate),
            .human = transfer::move(human)};
        GenerationRoute route{transfer::move(service), transfer::move(endpoint), input.poll,
                              capture, input.retry};
        if (!claim && (capture || ordinary_human)) {
            if (ordinary_human &&
                keepalive_account({keepalive::Action::clear}).code != keepalive::Code::ok) {
                done(
                    HostGenerateResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "native ordinary cache retirement refused")));
                return;
            }
            auto previous = keepalive_->retire();
            if (previous) {
                auto operation =
                    previous->service.drop_keepalive({std::exchange(previous->ticket, {})});
                auto resume = ff_static::bind_once(
                    [this](auto route, auto command, auto stream, auto done,
                           CloseResult result) noexcept {
                        if (std::holds_alternative<Failure>(result))
                            done(HostGenerateResult(std::get<Failure>(transfer::move(result))));
                        else
                            this->open_generation(transfer::move(route), transfer::move(command),
                                                  transfer::move(stream), std::nullopt,
                                                  transfer::move(done));
                    },
                    transfer::move(route), transfer::move(command), transfer::move(stream),
                    transfer::move(done));
                // The large detached opening belongs to this one cold continuation,
                // not every inline invocation slot.
                invoke(transfer::move(operation), Extent::not_submitted,
                       [task = std::make_unique<decltype(resume)>(transfer::move(resume))](
                           CloseResult result) noexcept { (*task)(transfer::move(result)); });
                return;
            }
        }
        std::optional<CompactCarrier> carrier;
        if (claim)
            carrier.emplace(CompactCarrier{*claim, transfer::move(hot)});
        this->open_generation(transfer::move(route), transfer::move(command),
                              transfer::move(stream), transfer::move(carrier),
                              transfer::move(done));
    }
    struct GenerationRoute {
        BoundService service;
        std::string endpoint;
        bool poll, capture;
        RetryOptions retry;
    };
    struct CompactCarrier {
        HostNumber token;
        std::optional<budget::PaidHotCompact> hot;
    };
    template <class Done>
    void open_generation(GenerationRoute route, Generate command, HostStreams::Generation stream,
                         std::optional<CompactCarrier> carrier, Done done) {
        auto continuation = stream.continuation;
        if (continuation &&
            !continuation->binding->can_start(continuation->ticket, continuation->previous)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native recovery permit is not current")));
            return;
        }
        if (route.capture &&
            (!registry_.bind(route.endpoint).same_generation(route.service) ||
             (command.cache_scope && cache_turn_closed(command.cache_scope->turn)))) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native generation binding retired")));
            return;
        }
        auto claimed =
            carrier ? keepalive_.borrow_ro()->claim(carrier->token, route.endpoint, route.service)
                    : std::nullopt;
        if (carrier && (!claimed || !left_current(claimed->left))) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native compact token retired")));
            return;
        }
        if (carrier && carrier->hot &&
            (carrier->token.value != carrier->hot->key.carrier || !paid_carrier_ ||
             !paid_carrier_->source ||
             check_hot_compact(*carrier->hot, paid_carrier_->source->catalog) !=
                 budget::PaidHotCompactCheck::ok)) {
            done(HostGenerateResult(
                host_failure(FailureKind::closed, Extent::not_submitted,
                             "native paid compact carrier changed before opening")));
            return;
        }
        if (carrier && stream.candidate) {
            if (!paid_carrier_ || paid_carrier_->token != carrier->token.value) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "native paid compact carrier not bound")));
                return;
            }
            auto permit = keepalive_account_.apply({keepalive::Action::valid,
                                                    paid_carrier_->account, paid_carrier_->epoch,
                                                    paid_carrier_->binding, anchor::now() / 1000.});
            if (!permit.accepted) {
                done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                     "native paid compact permit unavailable")));
                return;
            }
        }
        const auto cache_ownership =
            stream.human && !stream.human->cache_turn.empty() &&
                    command.context.purpose == GenerationPurpose::conversation
                ? HostCacheOwnership::dialogue_turn
                : HostCacheOwnership::none;
        auto number = streams_->prepare(route.service, route.poll, transfer::move(stream));
        if (!number) {
            done(HostGenerateResult(host_failure(FailureKind::unavailable)));
            return;
        }
        if (carrier && carrier->hot) {
            auto const* key = &carrier->hot->key;
            auto admitted =
                keepalive_account_.apply({keepalive::Action::claim, key->account, key->anchor.epoch,
                                          key->anchor.binding, reminder::clock_now()});
            if (!admitted.accepted || admitted.id != key->account) {
                streams_->refuse(*number);
                done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                     "native paid compact claim refused")));
                return;
            }
            hot_claim_.emplace(HotCompactClaim{*std::exchange(carrier->hot, {}), *number});
        }
        if (continuation && !continuation->binding->begin(continuation->ticket,
                                                          continuation->previous, command.request))
            host_invariant("native recovery opening lost its exact permit");
        if (route.capture)
            keepalive_->capture(*number, bool(carrier));
        if (claimed)
            command.cache_scope->compact_claim.emplace(claimed->ticket);
        if (route.retry.limit > 1) {
            if (!retries_.try_emplace(number->value, route.service, command, route.retry).second)
                host_invariant("logical retry stream reused");
        }
        auto operation = continuation ? route.service.continue_generation(transfer::move(command))
                                      : route.service.generate(transfer::move(command));
        invoke(
            transfer::move(operation), Extent::not_submitted,
            ff_static::bind_once(
                [this, number = *number, cache_ownership](auto claimed, auto done,
                                                          GenerateResult result) noexcept {
                    if (auto* opened = std::get_if<StreamOpened>(&result)) {
                        if (auto* slot = retry_slot(number))
                            slot->attempt.opened(opened->id);
                        streams_->publish(number, opened->id, false);
                        streams_->anchor_prepared(number, &opened->evidence);
                        HostOpened receipt{number, opened->wire_bytes, -1,
                                           std::exchange(opened->evidence, {})};
                        receipt.cache_ownership = cache_ownership;
                        done(HostGenerateResult(transfer::move(receipt)));
                    } else {
                        auto error = std::get<Failure>(transfer::move(result));
                        if (auto* slot = retry_slot(number)) {
                            auto decision = slot->attempt.reject(&error);
                            if (decision.retry) {
                                slot->pending.reset(
                                    std::make_unique<AttemptNotice>(
                                        AttemptRejected{slot->attempt.response_id(),
                                                        slot->attempt.index(), decision.delay_ms,
                                                        static_cast<std::uint8_t>(decision.reason),
                                                        transfer::move(error)})
                                        .release());
                                streams_->publish(number, {0}, true);
                                done(HostGenerateResult(HostOpened{number, 0, -1, {}, {}, true}));
                                return;
                            }
                            slot->attempt.retire(true);
                            retries_.erase(number.value);
                        }
                        streams_->refuse(number);
                        if (claimed) {
                            auto drop = claimed->service.drop_keepalive(
                                {std::exchange(claimed->ticket, {})});
                            invoke(
                                transfer::move(drop), Extent::not_submitted,
                                ff_static::bind_once(
                                    [this, number](auto error, auto done,
                                                   CloseResult released) noexcept {
                                        if (hot_claim_ &&
                                            hot_claim_->stream.value == number.value) {
                                            if (std::holds_alternative<Failure>(released) ||
                                                !retire_hot_claim(number)) {
                                                done(HostGenerateResult(host_failure(
                                                    FailureKind::unavailable, Extent::not_submitted,
                                                    "native paid compact carrier retirement unconfirmed")));
                                                return;
                                            }
                                        } else if (std::holds_alternative<Failure>(released))
                                            std::fputs(
                                                "native model host: refused compact carrier release refused\n",
                                                stderr);
                                        done(HostGenerateResult(transfer::move(error)));
                                    },
                                    transfer::move(error), transfer::move(done)));
                            return;
                        }
                        done(HostGenerateResult(transfer::move(error)));
                    }
                },
                transfer::move(claimed), transfer::move(done)));
    }
    CompactStarted begin_compact(CompactStart input) {
        if (input.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter opaque program");
        if (!catalog_current(input.seed.catalog, input.seed.endpoint))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "stale compact catalogue generation");
        return streams_->compacts.begin(transfer::move(input));
    }
    compact::Step control_compact(compact::Control input) {
        return streams_->compacts.control(input);
    }
    compact::CatalogueCompleted finalize_catalogue_compact(HostNumber input) {
        compact::AttemptId id{input.value};
        auto catalogue = streams_.borrow_ro()->compacts.catalogue(id);
        const bool current = catalogue && catalog_current(catalogue, catalogue->endpoint);
        return streams_->compacts.complete_catalogue(id, current);
    }
    compact::ReplayCompleted complete_compact_replay(compact::CompleteReplay input) {
        auto catalogue = streams_.borrow_ro()->compacts.catalogue(input.attempt);
        if (catalogue)
            input.same_adapter.emplace(catalog_current(catalogue, catalogue->endpoint));
        return streams_->compacts.complete_replay(input);
    }
    compact::FailureDisposition finish_compact(compact::Finish input) {
        auto found = compact_programs_.find(input.attempt.value);
        if (found != compact_programs_.end() && found->second->busy)
            return compact::FailureDisposition::invalid;
        auto result = streams_->compacts.finish(input);
        if (result != compact::FailureDisposition::invalid)
            compact_programs_.erase(input.attempt.value);
        return result;
    }
    template <class Done>
    void prepare_compact_count(HostAux input, compact::AttemptId attempt, compact::CountStage stage,
                               budget::GenerateSeed seed, CountProjection projection, Done done) {
        if (seed.hot_compact) {
            done(HostBudgetOpening(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "paid semantic compact cannot enter provider compact count")));
            return;
        }
        std::optional<ir::RequestRef> successor;
        if (stage == compact::CountStage::successor) {
            auto wire = project_measured_input(seed.right, std::exchange(projection, {}));
            if (std::holds_alternative<Failure>(wire)) {
                done(HostBudgetOpening(std::get<Failure>(transfer::move(wire))));
                return;
            }
            successor.emplace(std::get<ir::RequestRef>(transfer::move(wire)));
            if (!streams_.borrow_ro()->compacts.verifies_successor(attempt, &*successor)) {
                done(HostBudgetOpening(host_failure(FailureKind::invalid_request,
                                                    Extent::not_submitted,
                                                    "compact successor lost its owned replay")));
                return;
            }
        }
        auto prepared = streams_->compacts.prepare(attempt, stage, &seed);
        if (auto* value = std::get_if<compact::CountReceipt>(&prepared)) {
            done(HostBudgetOpening(*value));
            return;
        }
        if (auto* failure = std::get_if<Failure>(&prepared)) {
            done(HostBudgetOpening(std::exchange(*failure, {})));
            return;
        }
        auto wire = successor ? std::variant<ir::RequestRef, Failure>(*transfer::move(successor))
                              : project_measured_input(std::exchange(seed.right, {}),
                                                       transfer::move(projection));
        if (std::holds_alternative<Failure>(wire)) {
            done(HostBudgetOpening(std::get<Failure>(transfer::move(wire))));
            return;
        }
        auto terms = std::get<compact::CountTerms>(transfer::move(prepared));
        prepare_scored_count(transfer::move(input), terms,
                             std::get<ir::RequestRef>(transfer::move(wire)), transfer::move(done));
    }
    template <class Done>
    void prepare_catalogue_successor(CatalogueSuccessorOpening input, Done done) {
        auto context = streams_.borrow_ro()->compacts.successor_context(input.attempt);
        if (!context) {
            done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "missing native compact successor context")));
            return;
        }
        auto limits = context->second;
        auto retained = (*transfer::move(context)).first;
        retained.guard.check_payload = true;
        retained.guard.check_route = true;
        limits.verify = false;
        prepare_owned_successor(
            {input.attempt, std::exchange(input.mount, {}), std::exchange(retained.scope, {}),
             std::exchange(retained.boundary, {}), transfer::move(retained).guard, limits,
             input.timeout_ms, input.poll},
            transfer::move(done), true);
    }
    template <class Done>
    void prepare_owned_successor(OwnedSuccessorOpening input, Done done, bool retained_context) {
        if (!retained_context && bool(streams_.borrow_ro()->compacts.catalogue(input.attempt))) {
            done(OwnedSuccessorResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "catalogue compact requires retained successor context")));
            return;
        }
        auto built = streams_.borrow_ro()->compacts.successor(input.attempt, input.mount.endpoint(),
                                                              input.mount.model());
        if (auto* failure = std::get_if<Failure>(&built)) {
            done(OwnedSuccessorResult(std::exchange(*failure, {})));
            return;
        }
        auto candidate = std::get<compact::Attempts::SuccessorCandidate>(transfer::move(built));
        auto request = candidate.request();
        budget::Input context{{input.mount.spec()->endpoint_id, std::exchange(input.scope, {})},
                              std::exchange(input.boundary, {}),
                              "[]",
                              {},
                              {},
                              std::exchange(input.guard, {}),
                              {},
                              request->tools,
                              request->frozen_input,
                              {},
                              {},
                              {},
                              request->active_input};
        auto measured = measure_request(transfer::move(context), false, request, false);
        if (!measured.reply) {
            done(OwnedSuccessorResult(measured.reply));
            return;
        }
        if (!streams_.borrow_ro()->compacts.catalogue_matches(input.attempt, measured.catalog)) {
            done(OwnedSuccessorResult(budget::Reply{budget::Code::stale_catalog,
                                                    "native compact successor catalogue changed"}));
            return;
        }
        if (measured.right != request) {
            done(OwnedSuccessorResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "native successor measurement lost its exact input")));
            return;
        }
        auto bound = bind_budget_limits(input.limits, measured.catalog, measured.right);
        if (auto* refused = std::get_if<budget::Reply>(&bound)) {
            done(OwnedSuccessorResult(*refused));
            return;
        }
        // The constexpr budget runner settles synchronously; only owning
        // values are transferred to the subsequent I/O effect.
        auto plan = budget::local_plan(measured.reply, std::get<budget::Limits>(bound));
        if (!plan.measured || plan.policy.count != budget::CountAction::local) {
            done(OwnedSuccessorResult(
                budget::Reply{budget::Code::invalid, "invalid native successor budget plan"}));
            return;
        }
        auto reserved =
            streams_->compacts.reserve_successor(transfer::move(candidate), plan.policy.target);
        if (auto* refusal = std::get_if<Failure>(&reserved)) {
            done(OwnedSuccessorResult(std::exchange(*refusal, {})));
            return;
        }
        // Preserve the checked catalogue binding. Dropping it remounts the
        // converter and loses the exact-count cache before ordinary preflight.
        HostAux args{{input.mount.spec()->endpoint_id, {}, input.timeout_ms},
                     AuxKind::count,
                     CountMode::generation,
                     0,
                     std::exchange(input.mount, {}),
                     input.poll,
                     {},
                     measured.catalog};
        prepare_scored_count(
            transfer::move(args), std::get<compact::CountTerms>(reserved), transfer::move(request),
            ff_static::bind_once(
                [](auto done, HostBudgetOpening result) noexcept {
                    std::visit(ff_static::bind_once(
                                   [](auto done, auto item) {
                                       using T = std::decay_t<decltype(item)>;
                                       if constexpr (std::is_same_v<T, budget::CountSettlement> ||
                                                     std::is_same_v<T, budget::SourceTier>)
                                           done(OwnedSuccessorResult(
                                               host_failure(FailureKind::protocol, Extent::unknown,
                                                            "invalid native successor receipt")));
                                       else
                                           done(OwnedSuccessorResult(transfer::move(item)));
                                   },
                                   transfer::move(done)),
                               transfer::move(result));
                },
                transfer::move(done)));
    }
    struct OwnedDescription {
        compact::AttemptId attempt;
        compact::OwnedOp operation;
        budget::GenerateSeed seed;
    };
    template <class Done>
    void prepare_owned_compact(HostAux input, compact::AttemptId attempt,
                               compact::OwnedOp operation, budget::GenerateSeed seed,
                               ir::RequestRef retained, Done done,
                               std::optional<HumanUsageEvidence> accounting, std::string debug_id) {
        if (operation != compact::OwnedOp::submit) {
            prepare_aux(transfer::move(input), transfer::move(done), {}, transfer::move(retained),
                        {}, OwnedDescription{attempt, operation, transfer::move(seed)}, {});
            return;
        }
        auto step = streams_->compacts.reserve_submission(attempt, &seed);
        if (step.action != compact::Action::submit) {
            done(HostAuxResult(step));
            return;
        }
        input.target = step.target;
        // Native opaque submission binds a detached projection with no extra left.
        // Only the physical submit credit (never description or counting) logs.
        if (debug_id.empty()) {
            prepare_aux(transfer::move(input), transfer::move(done), {}, transfer::move(retained),
                        attempt, {}, transfer::move(accounting));
            return;
        }
        auto debug = human_debug::request(retained, debug_id);
        prepare_aux(transfer::move(input),
                    ff_static::bind_once(
                        [debug](auto debug_id, auto done, HostAuxResult value) noexcept {
                            if (auto* opened = std::get_if<HostOpened>(&value))
                                opened->debug_failure = debug;
                            else if (!debug_id.empty()) {
                                auto* failure = std::get_if<Failure>(&value);
                                human_debug::opaque_outcome(OpaqueDebugOutcome::refused,
                                                            failure ? failure->extent
                                                                    : Extent::not_submitted,
                                                            transfer::move(debug_id));
                            }
                            done(transfer::move(value));
                        },
                        transfer::move(debug_id), transfer::move(done)),
                    {}, transfer::move(retained), attempt, {}, transfer::move(accounting));
    }
    using CompactDescriptionDone = std::function<void(HostAuxResult)>;
    template <class Done>
    void describe_compact_input(GenerateOpening opening, compact::AttemptId attempt,
                                compact::OwnedOp operation, Done done, bool account_human,
                                std::string debug_id) {
        if (opening.seed.hot_compact || !opening.seed.right ||
            opening.seed.endpoint != opening.mount.endpoint() || !opening.timeout_ms ||
            !catalog_current(opening.seed.catalog, opening.seed.endpoint) ||
            !valid_measured_prefix(&opening.projection, bool(opening.left),
                                   opening.seed.active_input)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "invalid retained compact description binding"));
            return;
        }
        auto projected =
            project_measured_input(opening.seed.right, std::exchange(opening.projection, {}));
        if (std::holds_alternative<Failure>(projected)) {
            done(std::get<Failure>(transfer::move(projected)));
            return;
        }
        HostAux args{{opening.seed.endpoint, {}, opening.timeout_ms},
                     operation == compact::OwnedOp::submit ? AuxKind::compact
                                                           : AuxKind::describe_compact,
                     CountMode::generation,
                     0,
                     std::exchange(opening.mount, {}),
                     operation == compact::OwnedOp::submit && opening.poll,
                     std::exchange(opening.left, {}),
                     opening.seed.catalog};
        std::optional<HumanUsageEvidence> accounting;
        if (account_human) {
            auto identity =
                opening.seed.catalog ? human_identity(*opening.seed.catalog) : std::nullopt;
            if (operation != compact::OwnedOp::submit || !identity ||
                !valid_compact_tools(&opening.seed.right->tools,
                                     opening.seed.right->policy.tool_choice)) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "invalid human compact accounting binding"));
                return;
            }
            accounting.emplace(HumanUsageEvidence{*transfer::move(identity)});
        }
        prepare_owned_compact(
            transfer::move(args), attempt, operation, transfer::move(opening).seed,
            std::get<ir::RequestRef>(transfer::move(projected)), transfer::move(done),
            transfer::move(accounting), transfer::move(debug_id));
    }
    void describe_owned_compact_pair(OwnedCompactPair input, CompactDescriptionDone done) {
        auto id = input.attempt;
        auto pending =
            input.pending
                ? std::make_unique<GenerateOpening>(*std::exchange(input.pending, std::nullopt))
                : nullptr;
        // Each underlying callback uses the existing admission state machine;
        // the interpreter never receives an intermediate description decision.
        describe_compact_input(
            transfer::move(input).source, id, compact::OwnedOp::describe_source,
            ff_static::bind_once(
                [this, id](auto pending, auto done, HostAuxResult result) noexcept {
                    auto* step = std::get_if<compact::Step>(&result);
                    if (!step || step->action != (pending ? compact::Action::describe
                                                          : compact::Action::submit)) {
                        if (step && step->action != compact::Action::refused)
                            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                              "native compact description sequence changed"));
                        else
                            done(transfer::move(result));
                        return;
                    }
                    if (!pending) {
                        done(transfer::move(result));
                        return;
                    }
                    describe_compact_input(std::exchange(*pending, {}), id,
                                           compact::OwnedOp::describe_pending, transfer::move(done),
                                           false, {});
                },
                transfer::move(pending), transfer::move(done)),
            false, {});
    }
    bool compact_program_owned(compact::AttemptId id) const noexcept {
        return compact_programs_.contains(id.value) ||
               streams_.borrow_ro()->compacts.native_owned(id);
    }
    compact::ProgramEffect compact_effect(compact::AttemptId id) const noexcept {
        return streams_.borrow_ro()->compacts.program_effect(id);
    }
    void compact_yield(compact::AttemptId id, CompactProgramResult result, CompactDone done) {
        auto found = compact_programs_.find(id.value);
        if (found != compact_programs_.end())
            found->second->busy = false;
        done(transfer::move(result));
    }
    void compact_continue(compact::AttemptId id, CompactDone done) {
        defer(ff_static::bind_once(
            [this, id](auto done) noexcept {
                drive_compact_program(id, false, std::exchange(*done, {}), {});
            },
            std::make_unique<CompactDone>(transfer::move(done))));
    }
    template <class Result>
    void compact_count_result(compact::AttemptId id, Result value, CompactDone done) {
        if (auto* count = std::get_if<compact::CountReceipt>(&value)) {
            if (count->step.action == compact::Action::refused)
                compact_yield(id, count->step, transfer::move(done));
            else
                compact_continue(id, transfer::move(done));
            return;
        }
        std::visit(
            ff_static::bind_once(
                [this, id](auto finish, auto item) {
                    auto done = transfer::move(finish);
                    using T = std::decay_t<decltype(item)>;
                    if constexpr (std::is_same_v<T, HostOpened> || std::is_same_v<T, Failure> ||
                                  std::is_same_v<T, MountReply> || std::is_same_v<T, budget::Reply>)
                        compact_yield(id, transfer::move(item), transfer::move(done));
                    else
                        compact_yield(id,
                                      host_failure(FailureKind::protocol, Extent::unknown,
                                                   "unexpected compact program count receipt"),
                                      transfer::move(done));
                },
                transfer::move(done)),
            transfer::move(value));
    }
    void drive_compact_program(compact::AttemptId id, bool submit, CompactDone done,
                               std::string debug_id) {
        using E = compact::ProgramEffect;
        auto found = compact_programs_.find(id.value);
        if (found == compact_programs_.end()) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "unknown native compact program"));
            return;
        }
        auto* program = &*found->second;
        if (program->source.seed.opaque_prefix) {
            auto const* seed = &program->source.seed;
            auto route = seed->catalog ? compact_route(*seed->catalog) : std::nullopt;
            auto selected = seed->catalog
                                ? select_catalogue_route({seed->catalog->generation, {}, false})
                                : HostCatalogueRouteReceipt{HostCatalogCode::invalid};
            if (!route || route->mode != HostCompactMode::opaque_window ||
                selected.code != HostCatalogCode::ok ||
                selected.endpoint != std::optional<std::string>(seed->endpoint)) {
                compact_yield(id,
                              host_failure(FailureKind::invalid_request, Extent::unknown,
                                           "native opaque compact binding changed"),
                              transfer::move(done));
                return;
            }
        }
        auto effect = compact_effect(id);
        if (submit && effect != E::submit) {
            compact_yield(id,
                          host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                       "unexpected compact submission credit"),
                          transfer::move(done));
            return;
        }
        if (effect == E::pending && !program->pending) {
            compact_yield(id, CompactNeedPending{}, transfer::move(done));
            return;
        }
        if (effect == E::source || effect == E::pending) {
            auto opening = effect == E::source ? program->source : *program->pending;
            auto stage =
                effect == E::source ? compact::CountStage::source : compact::CountStage::pending;
            if (!catalog_current(opening.seed.catalog, opening.seed.endpoint) ||
                !opening.seed.right || opening.mount.endpoint() != opening.seed.endpoint ||
                !valid_measured_prefix(&opening.projection, bool(opening.left),
                                       opening.seed.active_input)) {
                compact_yield(id,
                              host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                           "invalid retained compact count binding"),
                              transfer::move(done));
                return;
            }
            HostAux args{{opening.seed.endpoint, {}, opening.timeout_ms},
                         AuxKind::count,
                         effect == E::source ? CountMode::compact_source : CountMode::generation,
                         0,
                         std::exchange(opening.mount, {}),
                         program->poll,
                         std::exchange(opening.left, {}),
                         opening.seed.catalog};
            prepare_compact_count(transfer::move(args), id, stage, std::exchange(opening.seed, {}),
                                  std::exchange(opening.projection, {}),
                                  ff_static::bind_once(
                                      [this, id](auto done, HostBudgetOpening value) noexcept {
                                          compact_count_result(id, transfer::move(value),
                                                               transfer::move(done));
                                      },
                                      transfer::move(done)));
            return;
        }
        if (effect == E::describe) {
            describe_owned_compact_pair(
                {program->source, program->pending, id},
                ff_static::bind_once(
                    [this, id](auto done, HostAuxResult value) noexcept {
                        if (auto* step = std::get_if<compact::Step>(&value);
                            step && step->action == compact::Action::submit) {
                            compact_continue(id, transfer::move(done));
                            return;
                        }
                        std::visit(ff_static::bind_once(
                                       [this, id](auto finish, auto item) {
                                           auto done = transfer::move(finish);
                                           using T = std::decay_t<decltype(item)>;
                                           if constexpr (std::is_same_v<T, Failure> ||
                                                         std::is_same_v<T, MountReply> ||
                                                         std::is_same_v<T, compact::Step>)
                                               compact_yield(id, transfer::move(item),
                                                             transfer::move(done));
                                           else
                                               compact_yield(
                                                   id,
                                                   host_failure(
                                                       FailureKind::protocol, Extent::not_submitted,
                                                       "unexpected compact description receipt"),
                                                   transfer::move(done));
                                       },
                                       transfer::move(done)),
                                   transfer::move(value));
                    },
                    transfer::move(done)));
            return;
        }
        if (effect == E::submit) {
            if (!submit) {
                compact_yield(id, CompactSubmitReady{}, transfer::move(done));
                return;
            }
            auto opening = program->source;
            opening.timeout_ms = program->timeout_ms;
            opening.poll = program->poll;
            describe_compact_input(
                transfer::move(opening), id, compact::OwnedOp::submit,
                ff_static::bind_once(
                    [this, id](auto done, HostAuxResult value) noexcept {
                        std::visit(
                            ff_static::bind_once(
                                [this, id](auto finish, auto item) {
                                    auto done = transfer::move(finish);
                                    using T = std::decay_t<decltype(item)>;
                                    if constexpr (std::is_same_v<T, HostOpened> ||
                                                  std::is_same_v<T, Failure> ||
                                                  std::is_same_v<T, MountReply> ||
                                                  std::is_same_v<T, compact::Step>)
                                        compact_yield(id, transfer::move(item),
                                                      transfer::move(done));
                                    else
                                        compact_yield(
                                            id,
                                            host_failure(FailureKind::protocol, Extent::unknown,
                                                         "unexpected compact submission receipt"),
                                            transfer::move(done));
                                },
                                transfer::move(done)),
                            transfer::move(value));
                    },
                    transfer::move(done)),
                program->account_human, transfer::move(debug_id));
            return;
        }
        if (effect == E::successor) {
            auto const* opening = &(program->pending ? *program->pending : program->source);
            prepare_catalogue_successor(
                {id, opening->mount, opening->timeout_ms, program->poll},
                ff_static::bind_once(
                    [this, id](auto done, OwnedSuccessorResult value) noexcept {
                        compact_count_result(id, transfer::move(value), transfer::move(done));
                    },
                    transfer::move(done)));
            return;
        }
        if (effect == E::binding) {
            auto value = finalize_catalogue_compact({id.value});
            if (std::holds_alternative<compact::CatalogueResult>(value)) {
                compact_programs_.erase(id.value);
                done(std::get<compact::CatalogueResult>(transfer::move(value)));
            } else if (std::holds_alternative<Failure>(value))
                compact_yield(id, std::get<Failure>(transfer::move(value)), transfer::move(done));
            else
                compact_yield(id, std::get<compact::Step>(value), transfer::move(done));
            return;
        }
        compact_yield(id,
                      host_failure(FailureKind::invalid_request, Extent::unknown,
                                   "native compact program physical effect not joined or refused"),
                      transfer::move(done));
    }
    void advance_compact_program(CompactProgramAdvance input, CompactDone done, bool native_bound,
                                 bool account_human, std::string debug_id) {
        auto id = input.attempt;
        auto found = compact_programs_.find(id.value);
        auto* program = found == compact_programs_.end() ? nullptr : found->second.get();
        if (input.start) {
            if (program || !input.measured || input.submit || !input.timeout_ms ||
                native_bound != bool(input.measured->seed.opaque_prefix) ||
                compact_effect(id) != compact::ProgramEffect::source) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "invalid native compact program start"));
                return;
            }
            program = compact_programs_
                          .emplace(id.value, std::make_unique<CompactProgram>(CompactProgram{
                                                 *std::exchange(input.measured, std::nullopt),
                                                 {},
                                                 input.timeout_ms,
                                                 input.poll,
                                                 false,
                                                 account_human}))
                          .first->second.get();
        } else if (!program || program->busy || input.poll != program->poll ||
                   native_bound != bool(program->source.seed.opaque_prefix)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "invalid native compact program credit"));
            return;
        } else if (input.measured) {
            if (input.submit || program->pending ||
                compact_effect(id) != compact::ProgramEffect::pending) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "unexpected compact pending input"));
                return;
            }
            program->pending.emplace(*std::exchange(input.measured, std::nullopt));
        }
        program->busy = true;
        drive_compact_program(id, input.submit, transfer::move(done), transfer::move(debug_id));
    }
    void advance_bound_opaque(BoundOpaqueAdvance input, CompactDone done) {
        auto id = input.attempt;
        if (!input.debug_submission_id.empty() && (input.start || !input.submit)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "compact diagnostic requires submission credit"));
            return;
        }
        if (!input.start) {
            if (input.accounting != GenerationAccounting::none) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "compact accounting may only bind at start"));
                return;
            }
            advance_compact_program({id, {}, 0, false, input.submit, false}, transfer::move(done),
                                    true, false, std::exchange(input.debug_submission_id, {}));
            return;
        }
        auto opening = *std::exchange(input.start, std::nullopt);
        auto* seed = &opening.seed;
        auto const* layout = &opening.projection;
        if (!id.value || input.submit || !seed->catalog || seed->semantic_prefix ||
            !seed->opaque_prefix || !seed->opaque_successor || !seed->right || seed->active_input ||
            seed->endpoint != seed->catalog->endpoint || layout->detached != seed->opaque_prefix ||
            layout->active || layout->active_input || layout->skip || !layout->leading.empty() ||
            !layout->preamble.empty() || !opening.timeout_ms || opening.poll ||
            !valid_compact_tools(&seed->right->tools, seed->right->policy.tool_choice)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "native opaque compact source binding changed"));
            return;
        }
        if (!streams_.borrow_ro()->compacts.matches_native_source(id, seed)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "opaque compact attempt does not own measured source"));
            return;
        }
        auto mount = bound_mount(*seed->catalog);
        auto route = compact_route(*seed->catalog);
        auto selected = select_catalogue_route({seed->catalog->generation, {}, false});
        if (!mount || !route || route->mode != HostCompactMode::opaque_window ||
            selected.code != HostCatalogCode::ok ||
            selected.endpoint != std::optional<std::string>(seed->endpoint)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "native opaque compact route unavailable"));
            return;
        }
        auto timeout = opening.timeout_ms;
        GenerateOpening measured{std::exchange(opening.seed, {}),
                                 std::exchange(opening.projection, {}),
                                 MountRequest(*transfer::move(mount)),
                                 {},
                                 timeout,
                                 false};
        advance_compact_program({id, transfer::move(measured), timeout, true, false, false},
                                transfer::move(done), true,
                                input.accounting == GenerationAccounting::human, {});
    }
    template <class Done>
    void prepare_retained_scored_count(HostAux input, HostCountPolicy terms,
                                       ir::RequestRef retained, ir::RequestRef original,
                                       Done done) {
        auto call = input.generation_count_call;
        if (call.value &&
            (!input.catalog ||
             !admit_generation_call(call, input.input.endpoint, input.catalog->generation) ||
             !generation_calls_.find(call.value)
                  ->second.budget.get()
                  .claim_count(transfer::move(original)))) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native generation count admission changed")));
            return;
        }
        prepare_scored_count(transfer::move(input), terms, transfer::move(retained),
                             ff_static::bind_once(
                                 [this, call](auto done, HostBudgetOpening result) {
                                     settle_generation_count_opening(call, &result);
                                     done(transfer::move(result));
                                 },
                                 transfer::move(done)));
    }
    template <class Done>
    void prepare_scored_count(HostAux input, HostCountPolicy terms, ir::RequestRef retained,
                              Done done) {
        prepare_aux(transfer::move(input),
                    ff_static::bind_once(
                        [this, terms](auto done, HostAuxResult value) noexcept {
                            if (auto* count = std::get_if<Counted>(&value)) {
                                auto receipt = streams_->settle_count<HostBudgetOpening>(
                                    terms, count->input_tokens, Extent::not_submitted);
                                done(transfer::move(receipt));
                            } else if (auto* stream = std::get_if<HostOpened>(&value))
                                done(HostBudgetOpening(*stream));
                            else if (std::holds_alternative<Failure>(value))
                                done(HostStreams::settle_failed_count<HostBudgetOpening>(
                                    terms, std::get<Failure>(transfer::move(value))));
                            else if (std::holds_alternative<MountReply>(value))
                                done(
                                    HostBudgetOpening(std::get<MountReply>(transfer::move(value))));
                            else
                                host_invariant("budget count returned unexpected evidence");
                        },
                        transfer::move(done)),
                    terms, transfer::move(retained), {}, {}, {});
    }
    template <class Done>
    void prepare_aux(HostAux input, Done done, std::optional<HostCountPolicy> terms,
                     ir::RequestRef retained, std::optional<compact::AttemptId> submission,
                     std::optional<OwnedDescription> description,
                     std::optional<HumanUsageEvidence> accounting) {
        if (input.mount) {
            if (input.mount->endpoint() != input.input.endpoint) {
                done(HostAuxResult(host_failure(FailureKind::invalid_request)));
                return;
            }
            auto mounted = mount(*std::exchange(input.mount, std::nullopt), input.catalog);
            if (!mounted.status || !mounted.pool) {
                done(HostAuxResult(transfer::move(mounted)));
                return;
            }
        }
        if (input.left && input.left->key.endpoint != input.input.endpoint) {
            done(HostAuxResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                            "native left endpoint mismatch")));
            return;
        }
        auto service = registry_.bind(std::exchange(input.input.endpoint, {}));
        if (!service) {
            done(HostAuxResult(host_failure(FailureKind::closed)));
            return;
        }
        bool split = bool(input.left) || bool(input.input.frozen_input) ||
                     bool(input.input.active_input) || (retained && retained->has_prefix());
        auto decoded = retained ? bind_left(transfer::move(retained), std::exchange(input.left, {}))
                                : decode_projection(std::exchange(input.input.request, {}),
                                                    std::exchange(input.left, {}),
                                                    std::exchange(input.input.right_batch, {}),
                                                    std::exchange(input.input.frozen_tools, {}),
                                                    std::exchange(input.input.frozen_input, {}),
                                                    std::exchange(input.input.message_slots, {}),
                                                    input.input.resolved_policy,
                                                    std::exchange(input.input.active_input, {}));
        if (std::holds_alternative<Failure>(decoded)) {
            done(HostAuxResult(std::get<Failure>(transfer::move(decoded))));
            return;
        }
        if (input.kind == AuxKind::describe_compact) {
            auto projected = std::get<ir::RequestRef>(transfer::move(decoded));
            auto retained = description ? projected : ir::RequestRef{};
            auto op = service.prepare_aux({transfer::move(projected), input.kind, input.mode,
                                           input.target, input.input.timeout_ms, split});
            invoke(transfer::move(op), Extent::not_submitted,
                   ff_static::bind_once(
                       [this, description = transfer::move(description)](
                           auto done, auto retained, AuxPrepareResult result) noexcept {
                           if (auto* evidence = std::get_if<CompactionEvidence>(&result)) {
                               if (description) {
                                   auto decision = streams_->compacts.authorize(
                                       description->attempt, description->operation,
                                       &description->seed, transfer::move(retained), &*evidence);
                                   if (decision.retained ||
                                       (decision.step.action != compact::Action::submit &&
                                        decision.step.action != compact::Action::describe)) {
                                       done(HostAuxResult(decision.step));
                                       return;
                                   }
                               }
                               done(HostAuxResult(
                                   std::get<CompactionEvidence>(transfer::move(result))));
                           } else if (std::holds_alternative<Failure>(result))
                               done(HostAuxResult(std::get<Failure>(transfer::move(result))));
                           else
                               host_invariant("compact evidence unexpectedly opened stream");
                       },
                       transfer::move(done), transfer::move(retained)));
            return;
        }
        auto number =
            streams_->prepare(service, input.poll,
                              HostStreams::Auxiliary{terms, submission, input.generation_count_call,
                                                     transfer::move(accounting)});
        if (!number) {
            done(HostAuxResult(host_failure(FailureKind::unavailable)));
            return;
        }
        auto operation =
            service.prepare_aux({std::get<ir::RequestRef>(transfer::move(decoded)), input.kind,
                                 input.mode, input.target, input.input.timeout_ms, split});
        invoke(transfer::move(operation), Extent::not_submitted,
               ff_static::bind_once(
                   [this, number = *number](auto done, AuxPrepareResult result) noexcept {
                       if (auto* opened = std::get_if<StreamOpened>(&result)) {
                           streams_->publish(number, opened->id, false);
                           done(HostAuxResult(HostOpened{
                               number, opened->wire_bytes, -1, {}, opened->compact_marker_count}));
                       } else {
                           streams_->refuse(number);
                           if (auto* counted = std::get_if<Counted>(&result))
                               done(HostAuxResult(*counted));
                           else if (std::holds_alternative<Failure>(result))
                               done(HostAuxResult(std::get<Failure>(transfer::move(result))));
                           else
                               host_invariant(
                                   "auxiliary stream unexpectedly returned compact evidence");
                       }
                   },
                   transfer::move(done)));
    }
    template <class Done> void finish_joined(HostNumber number, Observed joined, Done done) {
        auto waiter = drain_waiter_ && drain_waiter_->number.value == number.value
                          ? std::exchange(drain_waiter_, std::nullopt)
                          : std::nullopt;
        done(transfer::move(joined));
        if (waiter)
            defer((*transfer::move(waiter)).resume);
    }
    template <class Done> void finish_observation(HostNumber number, Observation value, Done done) {
        auto joined = streams_->pull_joined(number, transfer::move(value));
        finish_joined(number, transfer::move(joined), transfer::move(done));
    }
    void finish_retry_notice(HostNumber number, std::unique_ptr<AttemptNotice> notice,
                             RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry notice lost stream");
        auto lower = slot->attempt.lower().value_or(StreamId{0});
        auto joined = streams_->retry_joined(number, lower, transfer::move(notice));
        finish_joined(number, transfer::move(joined), transfer::move(done));
    }
    void retry_open(HostNumber number, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry open lost stream");
        auto command = slot->attempt.opening();
        if (!command) {
            this->finish_observation(number,
                                     host_failure(FailureKind::closed, Extent::not_submitted,
                                                  "native retry opening refused"),
                                     transfer::move(done));
            return;
        }
        invoke(
            *transfer::move(command), Extent::not_submitted,
            ff_static::bind_once(
                [this, number](auto done, GenerateResult result) noexcept {
                    auto* slot = retry_slot(number);
                    if (!slot)
                        host_invariant("native retry open join lost stream");
                    auto* attempt = &slot->attempt;
                    if (auto* opened = std::get_if<StreamOpened>(&result)) {
                        attempt->opened(opened->id);
                        if (attempt->cancelled()) {
                            streams_->replace_lower(number, opened->id);
                            attempt->complete();
                            this->finish_observation(number, Cancelled{}, transfer::move(done));
                            return;
                        }
                        finish_retry_notice(number,
                                            std::make_unique<AttemptNotice>(
                                                AttemptOpened{attempt->response_id(),
                                                              attempt->index(), opened->wire_bytes,
                                                              std::exchange(opened->evidence, {})}),
                                            transfer::move(done));
                    } else {
                        auto error = std::get<Failure>(transfer::move(result));
                        auto decision = attempt->reject(&error);
                        // Even exhausted re-open refusals carry the exact new attempt ID.
                        // A zero delay declares a terminal refusal, never another send.
                        finish_retry_notice(
                            number,
                            std::make_unique<AttemptNotice>(AttemptRejected{
                                attempt->response_id(), attempt->index(), decision.delay_ms,
                                static_cast<std::uint8_t>(decision.reason), transfer::move(error)}),
                            transfer::move(done));
                    }
                },
                transfer::move(done)));
    }
    void retry_delay(HostNumber number, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot || !slot->attempt.begin_delay())
            host_invariant("native retry delay admission invariant");
        auto delay = slot->attempt.delay_ms();
        auto opened = delays_.begin(
            {delay},
            ff_static::bind_once(
                [this, number](auto done, HostNumber receipt, DelayTaken result) noexcept {
                    auto* current = retry_slot(number);
                    if (!current || (current->timer.value && current->timer.value != receipt.value))
                        host_invariant("native retry timer receipt mismatch");
                    current->timer.value = 0;
                    bool elapsed = result.status && result.outcome == DelayOutcome::elapsed;
                    auto turn = streams_.borrow_ro()->cache_turn(number);
                    if (cache_turn_closed(turn))
                        current->attempt.request_cancel();
                    if (current->attempt.delay_joined(elapsed)) {
                        retry_open(number, transfer::move(done));
                    } else if (current->attempt.cancelled() ||
                               result.outcome == DelayOutcome::cancelled) {
                        this->finish_observation(number, Cancelled{}, transfer::move(done));
                    } else {
                        finish_observation(number,
                                           host_failure(FailureKind::unavailable,
                                                        Extent::not_submitted,
                                                        "native retry timer join failed; system=" +
                                                            std::to_string(result.system)),
                                           transfer::move(done));
                    }
                },
                done));
        if (!opened.status) {
            if (slot->attempt.delay_joined(false))
                host_invariant("native retry delay refused but advanced");
            finish_observation(number,
                               host_failure(FailureKind::unavailable, Extent::not_submitted,
                                            "native retry timer admission failed; system=" +
                                                std::to_string(opened.status.system)),
                               transfer::move(done));
        } else if (slot->attempt.state() == retry::Attempt::State::Waiting)
            slot->timer.value = opened.id.value;
    }
    void retry_next(HostNumber number, bool presentation, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry lost logical stream");
        using State = retry::Attempt::State;
        auto* attempt = &slot->attempt;
        if (slot->pending) {
            finish_retry_notice(number, std::exchange(slot->pending, {}), transfer::move(done));
            return;
        }
        if (attempt->cancelled() && attempt->state() == State::Terminal) {
            this->finish_observation(number, Cancelled{}, transfer::move(done));
            return;
        }
        if (attempt->state() == State::Ready) {
            retry_delay(number, transfer::move(done));
            return;
        }
        if (attempt->state() != State::Active || !attempt->lower()) {
            this->finish_observation(number,
                                     host_failure(FailureKind::closed, Extent::unknown,
                                                  "native logical retry is not active"),
                                     transfer::move(done));
            return;
        }
        auto operation = attempt->service().next({*attempt->lower()});
        invoke(
            transfer::move(operation), Extent::unknown,
            ff_static::bind_once(
                [this, number, presentation](auto pending_done, Observation value) noexcept {
                    auto done = transfer::move(pending_done);
                    auto* slot = retry_slot(number);
                    if (!slot)
                        host_invariant("native retry pull join lost stream");
                    auto* attempt = &slot->attempt;
                    attempt->observe(&value);
                    if (auto* failure = std::get_if<Failure>(&value)) {
                        auto decision = attempt->reject(&*failure);
                        if (!decision.retry) {
                            this->finish_observation(number, transfer::move(value),
                                                     transfer::move(done));
                            return;
                        }
                        // No new lower request until the exact rejected carrier physically joins.
                        auto close = attempt->service().close(
                            {*attempt->lower(), GenerationDisposition::discard, false});
                        invoke(transfer::move(close), Extent::unknown,
                               ff_static::bind_once(
                                   [this, number, decision](auto failure, auto done,
                                                            CloseResult result) noexcept {
                                       auto* current = retry_slot(number);
                                       if (!current)
                                           host_invariant("native rejected retry lost stream");
                                       auto* attempt = &current->attempt;
                                       auto* error = std::get_if<Failure>(&result);
                                       attempt->rejected_joined(!error);
                                       if (error) {
                                           error->extent = Extent::unknown;
                                           this->finish_observation(
                                               number, std::get<Failure>(transfer::move(result)),
                                               transfer::move(done));
                                           return;
                                       }
                                       if (attempt->cancelled()) {
                                           streams_->replace_lower(number, {0});
                                           this->finish_observation(number, Cancelled{},
                                                                    transfer::move(done));
                                           return;
                                       }
                                       finish_retry_notice(
                                           number,
                                           std::make_unique<AttemptNotice>(AttemptRejected{
                                               attempt->response_id(), attempt->index(),
                                               decision.delay_ms,
                                               static_cast<std::uint8_t>(decision.reason),
                                               transfer::move(failure)}),
                                           transfer::move(done));
                                   },
                                   std::get<Failure>(transfer::move(value)), transfer::move(done)));
                        return;
                    }
                    if (std::holds_alternative<Completed>(value) ||
                        std::holds_alternative<Cancelled>(value))
                        attempt->complete();
                    if (auto* activity = std::get_if<Activity>(&value);
                        presentation && activity && !activity->http_status &&
                        activity->headers.empty() && activity->evidence.empty() &&
                        !activity->wire_send && !activity->first_socket_frame) {
                        defer(ff_static::bind_once(
                            [this, number](auto done) noexcept {
                                retry_next(number, true, transfer::move(done));
                            },
                            transfer::move(done)));
                        return;
                    }
                    this->finish_observation(number, transfer::move(value), transfer::move(done));
                },
                transfer::move(done)));
    }
    template <class Done> void next_observed(HostNumber number, Done done) {
        next_observed(number, transfer::move(done), false);
    }
    template <class Done> void next_observed(HostNumber number, Done done, bool poll) {
        auto found = streams_->begin_pull(number, poll);
        if (auto* failure = std::get_if<Failure>(&found)) {
            done(HostObservation(std::exchange(*failure, {})));
            return;
        }
        auto entry = std::get<HostStreamAccess>(transfer::move(found));
        if (auto refusal = authorize_hot_pull(number)) {
            this->finish_observation(number, *transfer::move(refusal), transfer::move(done));
            return;
        }
        if (entry.heartbeat_token.value) {
            if (!heartbeat_current(entry.heartbeat_token)) {
                this->finish_observation(number,
                                         host_failure(FailureKind::closed, Extent::not_submitted,
                                                      "native keepalive token retired"),
                                         transfer::move(done));
                return;
            }
            streams_->authorize_heartbeat(number);
        }
        if (retry_slot(number)) {
            retry_next(number, false, transfer::move(done));
            return;
        }
        invoke(entry.service.next({entry.lower}), Extent::unknown,
               ff_static::bind_once(
                   [this, number](auto done, Observation value) noexcept {
                       this->finish_observation(number, transfer::move(value),
                                                transfer::move(done));
                   },
                   transfer::move(done)));
    }
    // One public presentation credit may consume several lower observations.
    // The generated host remains Pulling and retains the exact generation
    // throughout. Only a head, semantic value or terminal joins the credit.
    void presentation_step(HostNumber number, HostStreamAccess entry,
                           AsyncObservation::Producer producer) noexcept {
        auto operation = entry.service.next({entry.lower});
        invoke(transfer::move(operation), Extent::unknown,
               [this, number, producer](Observation value) noexcept {
                   if (auto* activity = std::get_if<Activity>(&value);
                       activity && !activity->http_status && activity->headers.empty() &&
                       activity->evidence.empty() && !activity->wire_send &&
                       !activity->first_socket_frame) {
                       // A new FF task avoids reentrant module calls and lets cancellation
                       // or drain run between heartbeat observations. The candidate task
                       // carries the same ticket; on rejection the original completion
                       // port joins the credit with an explicit failure.
                       auto resume = [this, number, producer]() noexcept {
                           auto access = streams_.borrow_ro()->pulling(number)
                                             ? streams_.borrow_ro()->lookup(number)
                                             : std::nullopt;
                           if (!access)
                               host_invariant("native presentation lost its pending stream");
                           presentation_step(number, std::exchange(*access, {}), producer);
                       };
                       static_assert(sizeof(decltype(resume)) <= Task::sbo_size &&
                                         alignof(decltype(resume)) <= Task::align,
                                     "presentation heartbeat continuation must remain inline");
                       Task continuation{transfer::move(resume)};
                       if (ff_->try_dispatch_batch(&continuation, 1) == 1)
                           return;
                       value.emplace<Failure>(
                           host_failure(FailureKind::unavailable, Extent::unknown,
                                        "native presentation continuation refused"));
                   }
                   this->finish_observation(number, transfer::move(value),
                                            [producer](Observed joined) noexcept {
                                                producer.complete(transfer::move(joined));
                                            });
               });
    }
    void next_presentation(HostNumber number, AsyncObservation::Producer producer) noexcept {
        auto found = streams_->begin_pull(number, true);
        if (std::holds_alternative<Failure>(found)) {
            producer.complete(HostObservation(std::get<Failure>(transfer::move(found))));
            return;
        }
        auto entry = std::get<HostStreamAccess>(transfer::move(found));
        if (auto refusal = authorize_hot_pull(number)) {
            this->finish_observation(number, *transfer::move(refusal),
                                     [producer](Observed joined) noexcept {
                                         producer.complete(transfer::move(joined));
                                     });
            return;
        }
        if (entry.heartbeat_token.value) {
            if (!heartbeat_current(entry.heartbeat_token)) {
                this->finish_observation(number,
                                         host_failure(FailureKind::closed, Extent::not_submitted,
                                                      "native keepalive token retired"),
                                         [producer](Observed joined) noexcept {
                                             producer.complete(transfer::move(joined));
                                         });
                return;
            }
            streams_->authorize_heartbeat(number);
        }
        if (retry_slot(number)) {
            retry_next(number, true, [producer](Observed joined) noexcept {
                producer.complete(transfer::move(joined));
            });
            return;
        }
        presentation_step(number, transfer::move(entry), producer);
    }
    template <class Done> void cancel(HostNumber number, Done done) {
        auto entry = streams_.borrow_ro()->lookup(number);
        if (!entry) {
            done(CancelResult(host_failure(FailureKind::closed, Extent::unknown)));
            return;
        }
        if (!invalidate_hot_book(number)) {
            done(CancelResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                           "native paid compact cancellation claim unconfirmed")));
            return;
        }
        if (auto* slot = retry_slot(number)) {
            using State = retry::Attempt::State;
            slot->attempt.request_cancel();
            auto state = slot->attempt.state();
            if (state == State::Waiting && slot->timer.value) {
                auto status = delays_.cancel(slot->timer);
                if (!status) {
                    done(CancelResult(host_failure(FailureKind::unavailable, Extent::unknown,
                                                   "native retry timer cancellation refused")));
                    return;
                }
            }
            if (!slot->attempt.lower() || state == State::JoiningRejected) {
                done(CancelResult(CancelSignalled{}));
                return;
            }
        }
        invoke(entry->service.cancel({entry->lower}), Extent::unknown, transfer::move(done));
    }
    template <class Done> void close(HostNumber number, Done done) {
        close(number, transfer::move(done), GenerationDisposition::discard, true);
    }
    template <class Done>
    void close(HostNumber number, Done done, GenerationDisposition disposition,
               bool retain_carrier) {
        auto entry = streams_->begin_close(number);
        if (!entry) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::unknown)));
            return;
        }
        if (auto* slot = retry_slot(number); slot && !slot->attempt.lower()) {
            if (disposition == GenerationDisposition::accept) {
                streams_->close_failed(number);
                done(CloseResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                              "native retry has no accepted carrier")));
                return;
            }
            slot->attempt.request_cancel();
            slot->attempt.retire(true);
            retries_.erase(number.value);
            join_generation_effect(streams_->join(number, false), number);
            done(CloseResult(Joined{}));
            return;
        }
        auto endpoint = disposition == GenerationDisposition::accept
                            ? streams_.borrow_ro()->capture_endpoint(number)
                            : std::string{};
        bool authorize = retain_carrier && !endpoint.empty() &&
                         registry_.bind(endpoint).same_generation(entry->service) &&
                         keepalive_.borrow_ro()->latest_capture.value == number.value;
        auto capture_left = authorize ? streams_.borrow_ro()->capture_left(number) : std::nullopt;
        auto service = entry->service;
        // Stateless shape streams physically join on terminal presentation.
        // Acceptance of host-local cache source evidence is not shape-level
        // carrier acceptance; the latter is reserved for real provider scope.
        auto host_only = streams_.borrow_ro()->host_anchor_only(number);
        auto operation =
            service.close({entry->lower, host_only ? GenerationDisposition::discard : disposition,
                           authorize && !host_only});
        invoke(
            transfer::move(operation), Extent::unknown,
            ff_static::bind_once(
                [this, number, service = transfer::move(service), authorize, disposition](
                    auto endpoint, auto capture_left, auto done, CloseResult result) noexcept {
                    if (auto* joined = std::get_if<Joined>(&result)) {
                        if (auto* slot = retry_slot(number)) {
                            slot->attempt.retire(true);
                            retries_.erase(number.value);
                        }
                        join_generation_effect(
                            streams_->join(number, disposition == GenerationDisposition::accept),
                            number);
                        if (!retire_hot_claim(number)) {
                            done(CloseResult(
                                host_failure(FailureKind::unavailable, Extent::not_submitted,
                                             "native paid compact claim retirement unconfirmed")));
                            return;
                        }
                        if (joined->carrier) {
                            auto left = joined->carrier_requires_current_left
                                            ? transfer::move(capture_left)
                                            : std::nullopt;
                            bool current =
                                authorize && registry_.bind(endpoint).same_generation(service) &&
                                left_current(left) &&
                                keepalive_.borrow_ro()->latest_capture.value == number.value;
                            if (current) {
                                keepalive_->install({number, std::exchange(endpoint, {}), service,
                                                     *joined->carrier, std::exchange(left, {})});
                                joined->keepalive_token = number.value;
                            } else {
                                // A retired offer cannot escape as host authority.
                                if (joined->anthropic)
                                    joined->anthropic->keepalive_available = false;
                                auto drop = service.drop_keepalive(
                                    {*std::exchange(joined->carrier, std::nullopt)});
                                auto continuation = ff_static::bind_once(
                                    [](auto result, auto done, CloseResult released) noexcept {
                                        if (std::holds_alternative<Failure>(released))
                                            std::fputs(
                                                "native model host: stale keepalive carrier release refused\n",
                                                stderr);
                                        done(transfer::move(result));
                                    },
                                    CloseResult(std::exchange(*joined, {})), transfer::move(done));
                                invoke(transfer::move(drop), Extent::not_submitted,
                                       transfer::move(continuation));
                                return;
                            }
                        }
                    } else
                        streams_->close_failed(number);
                    done(transfer::move(result));
                },
                transfer::move(endpoint), transfer::move(capture_left), transfer::move(done)));
    }
    std::optional<usage::Identity> human_identity(replay::CatalogBinding binding) const {
        if (!usage_ledger_.configured())
            return {};
        return endpoint_configuration_.usage_identity(transfer::move(binding));
    }
    // Called only after the physically joined, successful ordinary human
    // response has been accepted by the existing usage owner. Diagnostic
    // failures are reported independently from the generation outcome.
    bool record_human_reminder(BoundService service, reminder::Capture value, bool reported,
                               std::uint64_t input, std::uint64_t token,
                               std::optional<keepalive::Usage> paid, std::string provider,
                               std::string turn) {
        if (pending_catalog_ || !endpoint_configuration_.matches(value.source.catalog))
            return false;
        const bool eligible = token && paid && !turn.empty() && value.source.paid_carrier_capture &&
                              !value.source.lifetime.requested_ttls.empty() &&
                              heartbeat_current({token});
        auto source =
            eligible
                ? std::optional<PaidSource>(PaidSource{value.source.catalog, transfer::move(turn)})
                : std::nullopt;
        auto lifetime = eligible ? service.describe_cache_descriptor(value.source.lifetime)
                                 : service.describe_cache(value.source.lifetime);
        if (!lifetime) {
            std::fputs("native cache reminder lifetime descriptor refused\n", stderr);
            return false;
        }
        auto timestamp = reminder::utc_now();
        if (!timestamp) {
            std::fputs("native cache reminder wall clock unavailable\n", stderr);
            return false;
        }
        auto now = reminder::clock_now();
        auto epoch = value.epoch, binding = value.source.binding;
        auto planned = value.planned;
        auto recorded =
            reminders_.apply(reminder::successful(transfer::move(value), lifetime.value, now,
                                                  *transfer::move(timestamp), reported, input));
        if (recorded.code != reminder::Code::ok) {
            std::fputs("native cache reminder observation refused\n", stderr);
            return false;
        }
        if (!token || !eligible || !paid || !lifetime.value.paid)
            return false;
        auto terms = *lifetime.value.paid;
        terms.ttl = std::min(terms.ttl, lifetime.value.ttl);
        auto receipt = keepalive_account({keepalive::Action::capture,
                                          0,
                                          transfer::move(epoch),
                                          transfer::move(binding),
                                          now,
                                          planned,
                                          terms,
                                          *paid,
                                          false,
                                          transfer::move(provider),
                                          {},
                                          token});
        if (receipt.code != keepalive::Code::ok)
            std::fputs("native paid cache capture refused\n", stderr);
        if (receipt.accepted && !receipt.release_carrier && paid_carrier_ &&
            paid_carrier_->account == receipt.id && paid_carrier_->token == token) {
            paid_carrier_->source.emplace(*transfer::move(source));
            return true;
        }
        if (receipt.accepted &&
            keepalive_account({keepalive::Action::clear}).code != keepalive::Code::ok)
            std::fputs("native inactive paid cache account retirement refused\n", stderr);
        return false;
    }
    template <class Done>
    void settle_human_join(BoundService service, std::unique_ptr<HumanUsageEvidence> evidence,
                           HumanCloseReceipt receipt, Done done) {
        if (auto* joined = std::get_if<Joined>(&receipt.physical)) {
            const bool reported = evidence->facts && reminder::input_reported(&*evidence->facts);
            const auto input =
                reported
                    ? static_cast<std::uint64_t>(std::max<std::int64_t>(0, evidence->facts->input))
                    : 0;
            auto accounting =
                evidence->invalid
                    ? usage::Reply{usage::Code::invalid}
                    : usage_ledger_.finish_human(
                          std::exchange(evidence->identity, {}), std::exchange(evidence->facts, {}),
                          evidence->extent == Extent::submitted, evidence->success);
            bool retained = false;
            const bool retired =
                !receipt.cache_retirement ||
                std::holds_alternative<CacheTurnRetired>(*receipt.cache_retirement);
            if (accounting.code == usage::Code::ok && accounting.accepted && evidence->success &&
                evidence->extent == Extent::submitted && evidence->reminder)
                retained = record_human_reminder(
                    transfer::move(service), *std::exchange(evidence->reminder, std::nullopt),
                    reported, input, retired ? joined->keepalive_token : 0,
                    std::exchange(evidence->paid_usage, {}),
                    std::exchange(evidence->actual_provider, {}),
                    std::exchange(evidence->cache_turn, {}));
            const auto token = HostNumber{retained ? 0 : joined->keepalive_token};
            if (token.value) {
                joined->keepalive_token = 0;
                joined->carrier.reset();
                if (joined->anthropic)
                    joined->anthropic->keepalive_available = false;
            }
            HumanCloseReceipt settled{std::exchange(receipt.physical, {}),
                                      transfer::move(accounting), receipt.debug_failure,
                                      std::exchange(receipt.cache_retirement, {})};
            if (!token.value) {
                done(transfer::move(settled));
                return;
            }
            drop_keepalive({token},
                           ff_static::bind_once(
                               [](auto receipt, auto done, CloseResult released) {
                                   if (std::holds_alternative<Failure>(released))
                                       std::fputs(
                                           "native rejected paid cache carrier release refused\n",
                                           stderr);
                                   done(std::exchange(*receipt, {}));
                               },
                               std::make_unique<HumanCloseReceipt>(transfer::move(settled)),
                               transfer::move(done)));
            return;
        }
        done(transfer::move(receipt));
    }
    template <class Done> void close_human(HostNumber number, bool retain_cache, Done done) {
        auto [evidence, entry] = std::pair{streams_.borrow_ro()->human_evidence(number),
                                           streams_.borrow_ro()->lookup(number)};
        if (!evidence || !entry) {
            done(HumanCloseReceipt{
                CloseResult(host_failure(FailureKind::invalid_request, Extent::unknown,
                                         "missing human accounting stream"))});
            return;
        }
        const bool accept_plan = retain_cache && !evidence->cache_turn.empty() &&
                                 evidence->success && !evidence->invalid &&
                                 evidence->extent == Extent::submitted;
        const bool retain_carrier =
            accept_plan && evidence->capture_requested && evidence->paid_usage.has_value();
        close(number,
              ff_static::bind_once(
                  [this](auto pending_service, auto pending_evidence, auto pending_done,
                         CloseResult physical) {
                      auto service = transfer::move(pending_service);
                      auto evidence = transfer::move(pending_evidence);
                      auto done = transfer::move(pending_done);
                      HumanCloseReceipt receipt{transfer::move(physical)};
                      if (!std::holds_alternative<Joined>(receipt.physical) ||
                          !evidence->compact_retirement) {
                          this->settle_human_join(transfer::move(service), transfer::move(evidence),
                                                  transfer::move(receipt), transfer::move(done));
                          return;
                      }
                      // Paid compact has a private one-attempt scope. Resident scopes
                      // instead belong to the dialogue turn, not to the stream.
                      RetireCacheTurn retirement;
                      retirement.turn.assign(std::exchange(evidence->compact_retirement->turn, {}));
                      evidence->compact_retirement.reset();
                      closed_cache_turns_->insert(&retirement.turn);
                      auto operation = service.retire_cache_turn(transfer::move(retirement));
                      auto continuation = ff_static::bind_once(
                          [this](auto service, auto evidence, auto receipt, auto done,
                                 CacheRetireResult result) {
                              if (std::holds_alternative<Failure>(result))
                                  std::fputs("native paid compact cache turn retirement refused\n",
                                             stderr);
                              receipt->cache_retirement.emplace(transfer::move(result));
                              this->settle_human_join(
                                  transfer::move(service), transfer::move(evidence),
                                  std::exchange(*receipt, {}), transfer::move(done));
                          },
                          transfer::move(service), transfer::move(evidence),
                          std::make_unique<HumanCloseReceipt>(transfer::move(receipt)),
                          transfer::move(done));
                      invoke(transfer::move(operation), Extent::not_submitted,
                             transfer::move(continuation));
                  },
                  std::exchange(entry->service, {}),
                  std::make_unique<HumanUsageEvidence>(std::exchange(*evidence, {})),
                  transfer::move(done)),
              accept_plan ? GenerationDisposition::accept : GenerationDisposition::discard,
              retain_carrier);
    }
    template <class Done> void accept_stream(HostNumber number, Done done) {
        auto turn = streams_.borrow_ro()->cache_turn(number);
        if (cache_turn_closed(turn)) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::unknown,
                                          "native cache acceptance turn retired")));
            return;
        }
        close(number, transfer::move(done), GenerationDisposition::accept, true);
    }
    template <class Done> void prepare_keepalive(HostKeepaliveOpen input, Done done) {
        if (paid_carrier_ && paid_carrier_->token == input.token.value) {
            auto permit = keepalive_account_.apply({keepalive::Action::current,
                                                    paid_carrier_->account, paid_carrier_->epoch,
                                                    paid_carrier_->binding, anchor::now() / 1000.});
            if (!permit.accepted) {
                done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                     "native paid keepalive permit unavailable")));
                return;
            }
        }
        auto slot = keepalive_.borrow_ro()->current(input.token, input.endpoint);
        if (!slot || !input.timeout_ms ||
            !registry_.bind(input.endpoint).same_generation(slot->service) ||
            !left_current(slot->left)) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native keepalive token retired")));
            return;
        }
        auto number =
            streams_->prepare(slot->service, input.poll, HostStreams::Heartbeat{input.token});
        if (!number) {
            done(HostGenerateResult(host_failure(FailureKind::unavailable)));
            return;
        }
        invoke(slot->service.prepare_keepalive({std::exchange(slot->ticket, {}), input.timeout_ms}),
               Extent::not_submitted,
               ff_static::bind_once(
                   [this, number = *number](auto done, GenerateResult result) noexcept {
                       if (auto* opened = std::get_if<StreamOpened>(&result)) {
                           streams_->publish(number, opened->id, false);
                           done(
                               HostGenerateResult(HostOpened{number, opened->wire_bytes, -1,
                                                             std::exchange(opened->evidence, {})}));
                       } else {
                           streams_->refuse(number);
                           done(HostGenerateResult(std::get<Failure>(transfer::move(result))));
                       }
                   },
                   transfer::move(done)));
    }
    void complete_paid() {
        auto work = std::exchange(paid_work_, {});
        if (!work || !work->settled)
            host_invariant("native paid action completion lost owner");
        work->done(*std::exchange(work->settled, std::nullopt));
        if (paid_drain_) {
            auto resumed = *std::exchange(paid_drain_, std::nullopt);
            paid_drain_.reset();
            defer(transfer::move(resumed));
        }
    }
    void observe_paid_evidence(ProviderResponseEvidence value) {
        auto* work = &*paid_work_;
        if (value.usage) {
            if (!work->usage || !work->usage->final || value.usage->final)
                work->usage.emplace(*std::exchange(value.usage, std::nullopt));
        }
        if (value.actual_provider) {
            if (!work->provider.empty() && work->provider != *value.actual_provider)
                work->rejection.assign("provider_changed");
            else
                work->provider.assign(std::exchange(*value.actual_provider, {}));
        }
        if (value.input_transformations)
            for (auto item = (*value.input_transformations).cbegin();
                 item != (*value.input_transformations).cend(); ++item)
                if (item->action == "removed" &&
                    (item->type == "reasoning" || item->reason == "prefix_mismatch"))
                    work->rejection.assign("reasoning_removed");
    }
    void finish_paid() {
        auto* work = &*paid_work_;
        auto* physical = &work->receipt;
        const bool accepted = work->completed && work->head && *work->head >= 200 &&
                              *work->head < 300 && !work->stop && !physical->failure &&
                              !physical->physical_cleanup;
        auto evidence =
            work->usage ? reminder::settlement_usage(&*work->usage) : keepalive::Usage{};
        if (work->stop && work->rejection.empty())
            work->rejection.assign("cancelled");
        auto* key = &work->key;
        auto account = keepalive_account({keepalive::Action::settle,
                                          key->account,
                                          key->anchor.epoch,
                                          key->anchor.binding,
                                          reminder::clock_now(),
                                          work->started,
                                          {},
                                          evidence,
                                          accepted,
                                          std::exchange(work->provider, {}),
                                          std::exchange(work->rejection, {}),
                                          key->carrier});
        work->settled.emplace(PaidHeartbeatReceipt{
            .extent = physical->extent,
            .account = transfer::move(account),
            .failure = std::exchange(physical->failure, {}),
            .physical_cleanup = std::exchange(physical->physical_cleanup, {})});
        auto* receipt = &*work->settled;
        auto raw_usage = work->usage ? human_usage_facts(&*work->usage) : usage::Facts{};
        const auto estimated = receipt->account.last_cost * receipt->account.terms.price / 1000000.;
        auto accounting = usage_ledger_.apply(usage::Attempt{
            std::exchange(work->identity, {}),
            "keepalive:" + std::to_string(key->account) + ":" + std::to_string(work->attempt),
            accepted, true, transfer::move(raw_usage), estimated});
        receipt->accounting = accounting.code;
        receipt->accounted = accounting.accepted;
        receipt->accounting_observation.emplace(accounting.code == usage::Code::ok &&
                                                        accounting.accepted
                                                    ? usage_ledger_.apply(usage::ReadSnapshot{})
                                                    : transfer::move(accounting));
        const bool clean = receipt->account.code == keepalive::Code::ok &&
                           receipt->accounting == usage::Code::ok && receipt->accounted &&
                           !receipt->physical_cleanup;
        receipt->code = !clean                      ? PaidHeartbeatCode::failed
                        : receipt->account.accepted ? PaidHeartbeatCode::renewed
                                                    : PaidHeartbeatCode::stopped;
        if (!clean && paid_carrier_ && paid_carrier_->account == key->account &&
            paid_carrier_->token == key->carrier)
            if (keepalive_account({keepalive::Action::clear}).code != keepalive::Code::ok)
                std::fputs("native paid action failure account retirement refused\n", stderr);
        if (!clean || receipt->account.release_carrier) {
            drop_keepalive({{key->carrier}}, [this](CloseResult released) {
                if (std::holds_alternative<Failure>(released)) {
                    paid_work_->settled->carrier_cleanup.emplace(
                        std::get<Failure>(transfer::move(released)));
                    paid_work_->settled->code = PaidHeartbeatCode::failed;
                }
                complete_paid();
            });
            return;
        }
        complete_paid();
    }
    void close_paid() {
        auto* work = &*paid_work_;
        if (!work->stream) {
            finish_paid();
            return;
        }
        auto number = *work->stream;
        work->stream.reset();
        close(
            number,
            [this](CloseResult result) {
                if (std::holds_alternative<Failure>(result))
                    paid_work_->receipt.physical_cleanup.emplace(
                        std::get<Failure>(transfer::move(result)));
                finish_paid();
            },
            GenerationDisposition::discard, true);
    }
    void schedule_paid_next() {
        Task task{[this]() noexcept { paid_next(); }};
        if (ff_->try_dispatch_batch(&task, 1) == 1)
            return;
        paid_work_->receipt.failure.emplace(
            host_failure(FailureKind::unavailable, paid_work_->receipt.extent,
                         "native paid continuation admission refused"));
        close_paid();
    }
    void paid_next() {
        auto* work = &*paid_work_;
        if (work->stop) {
            close_paid();
            return;
        }
        if (work->receipt.extent == Extent::not_submitted) {
            auto const* key = &work->key;
            auto settings = configure_cache({});
            auto permit = keepalive_account_.apply({keepalive::Action::current, key->account,
                                                    key->anchor.epoch, key->anchor.binding,
                                                    reminder::clock_now()});
            if (!settings.storage || !settings.current || !settings.current->enabled ||
                settings.current->mode != cache_configuration::Mode::keep_alive ||
                !permit.accepted || !heartbeat_current({key->carrier})) {
                work->receipt.failure.emplace(
                    host_failure(FailureKind::closed, Extent::not_submitted,
                                 "native paid carrier retired before pull"));
                close_paid();
                return;
            }
            work->receipt.extent = Extent::unknown;
        }
        next_observed(
            *work->stream,
            [this](Observed result) {
                auto* work = &*paid_work_;
                auto* receipt = &work->receipt;
                if (auto* actual = std::get_if<HostObservation>(&result)) {
                    if (auto* activity = std::get_if<Activity>(&actual->value)) {
                        if (activity->http_status)
                            work->head.emplace(*activity->http_status);
                        if (activity->http_status || activity->wire_send ||
                            activity->first_socket_frame)
                            receipt->extent = Extent::submitted;
                        observe_paid_evidence(std::exchange(activity->evidence, {}));
                        schedule_paid_next();
                        return;
                    }
                    if (auto* terminal = std::get_if<KeepaliveCompleted>(&actual->value)) {
                        work->completed = true;
                        receipt->extent = Extent::submitted;
                        observe_paid_evidence(std::exchange(terminal->evidence, {}));
                    } else if (auto* error = std::get_if<Failure>(&actual->value)) {
                        if (receipt->extent != Extent::submitted ||
                            error->extent == Extent::submitted)
                            receipt->extent = error->extent;
                        observe_paid_evidence(std::exchange(error->evidence, {}));
                        receipt->failure.emplace(std::exchange(*error, {}));
                    } else if (std::holds_alternative<Cancelled>(actual->value))
                        work->stop = true;
                    else
                        receipt->failure.emplace(host_failure(FailureKind::protocol,
                                                              receipt->extent,
                                                              "unexpected paid cache observation"));
                } else
                    receipt->failure.emplace(host_failure(FailureKind::protocol, receipt->extent,
                                                          "unexpected paid cache receipt"));
                close_paid();
            },
            false);
    }
    template <class Done> void run_paid_heartbeat(PaidHeartbeat command, Done done) {
        if (paid_work_) {
            done(PaidHeartbeatReceipt{PaidHeartbeatCode::busy});
            return;
        }
        auto observation = configure_cache_observed({});
        auto* plan = observation.paid_deadline
                         ? std::get_if<keepalive::DeadlinePlan>(&*observation.paid_deadline)
                         : nullptr;
        if (!plan) {
            PaidHeartbeatReceipt receipt;
            receipt.refusal.emplace(
                observation.paid_deadline
                    ? std::get<keepalive::DeadlineRefusal>(*observation.paid_deadline)
                    : keepalive::DeadlineRefusal::unavailable);
            done(transfer::move(receipt));
            return;
        }
        if (plan->key != command.key || plan->expires_at != command.expires_at ||
            plan->action != keepalive::Decision::heartbeat) {
            PaidHeartbeatReceipt receipt;
            receipt.refusal.emplace(keepalive::DeadlineRefusal::stale);
            done(transfer::move(receipt));
            return;
        }
        const auto now = reminder::clock_now();
        if (now < plan->notice_at) {
            done(PaidHeartbeatReceipt{PaidHeartbeatCode::not_due});
            return;
        }
        auto identity = paid_carrier_ && paid_carrier_->source
                            ? human_identity(paid_carrier_->source->catalog)
                            : std::nullopt;
        if (!identity || now >= plan->expires_at) {
            PaidHeartbeatReceipt receipt;
            receipt.refusal.emplace(identity ? keepalive::DeadlineRefusal::expired
                                             : keepalive::DeadlineRefusal::unavailable);
            done(transfer::move(receipt));
            return;
        }
        auto* key = &command.key;
        auto admitted = keepalive_account_.apply(
            {keepalive::Action::begin, key->account, key->anchor.epoch, key->anchor.binding, now});
        if (!admitted.accepted) {
            auto refusal = admitted.code == keepalive::Code::ok
                               ? keepalive::DeadlineRefusal::no_action
                               : keepalive::DeadlineRefusal::unavailable;
            done(PaidHeartbeatReceipt{.refusal = refusal, .account = transfer::move(admitted)});
            return;
        }
        paid_work_.emplace(PaidWork{transfer::move(command).key, *transfer::move(identity), now,
                                    admitted.attempts, transfer::move(done)});
        prepare_keepalive(
            {{paid_work_->key.carrier}, paid_work_->key.anchor.endpoint, 30000, false},
            [this](HostGenerateResult result) {
                if (auto* opened = std::get_if<HostOpened>(&result)) {
                    paid_work_->stream.emplace(opened->id);
                    schedule_paid_next();
                } else {
                    if (auto* error = std::get_if<Failure>(&result)) {
                        paid_work_->receipt.extent = error->extent;
                        paid_work_->receipt.failure.emplace(
                            std::get<Failure>(transfer::move(result)));
                    } else
                        paid_work_->receipt.failure.emplace(
                            host_failure(FailureKind::unavailable, Extent::not_submitted,
                                         "paid carrier opening refused"));
                    finish_paid();
                }
            });
    }
    PaidHeartbeatCancelReceipt cancel_paid_heartbeat(PaidHeartbeatCancel command) {
        if (!paid_work_ || paid_work_->key != command.key ||
            (paid_work_->settled && paid_work_->settled->account.id))
            return {};
        paid_work_->stop = true;
        return {true};
    }
    template <class Done> void drop_keepalive(HostDropKeepalive input, Done done) {
        auto slot = keepalive_->drop(input.token);
        if (!slot) {
            done(CloseResult(Joined{})); // idempotent, never drops a different token
            return;
        }
        invoke(slot->service.drop_keepalive({std::exchange(slot->ticket, {})}),
               Extent::not_submitted, transfer::move(done));
    }
    template <class Done> void configure_catalog(HostCatalogUpdate input, Done done) {
        if (pending_selection_ || pending_catalog_) {
            done(HostCatalogReceipt{HostCatalogCode::busy, endpoint_configuration_.generation()});
            return;
        }
        auto plan = endpoint_configuration_.prepare(transfer::move(input));
        if (plan.receipt.code != HostCatalogCode::ok) {
            done(std::exchange(plan.receipt, {}));
            return;
        }
        pending_catalog_.emplace(transfer::move(plan));
        auto publish = ff_static::bind_once(
            [this](auto done, CloseResult retired) noexcept {
                if (std::holds_alternative<Failure>(retired)) {
                    done(fail_catalog(std::get<Failure>(transfer::move(retired))));
                    return;
                }
                pending_catalog_->receipt.transports_retired =
                    endpoint_configuration_.generation() != 0;
                EndpointIds ids;
                for (auto it = pending_catalog_->entries.cbegin();
                     it != pending_catalog_->entries.cend(); ++it)
                    ids.values.push_back(it->first);
                auto retained = retain(transfer::move(ids));
                if (!retained) {
                    done(fail_catalog(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                   "native endpoint catalogue retention refused")));
                    return;
                }
                auto result =
                    endpoint_configuration_.commit(*std::exchange(pending_catalog_, std::nullopt));
                pending_catalog_.reset();
                done(transfer::move(result));
            },
            done);
        if (!endpoint_configuration_.generation()) {
            publish(CloseResult(Joined{}));
            return;
        }
        auto cleared = keepalive_account({keepalive::Action::clear});
        if (cleared.code != keepalive::Code::ok) {
            done(fail_catalog(
                host_failure(FailureKind::unavailable, Extent::not_submitted,
                             "native catalogue keepalive account retirement refused")));
            return;
        }
        pending_catalog_->receipt.keepalive_cleared = true;
        auto old = keepalive_->retire();
        auto retire = ff_static::bind_once(
            [this](auto publish, CloseResult released) noexcept {
                if (std::holds_alternative<Failure>(released)) {
                    publish(transfer::move(released));
                    return;
                }
                this->activate_endpoint("", transfer::move(publish));
            },
            transfer::move(publish));
        if (old)
            invoke(old->service.drop_keepalive({std::exchange(old->ticket, {})}),
                   Extent::not_submitted, transfer::move(retire));
        else
            retire(CloseResult(Joined{}));
    }
    template <class Done>
    void configure_persisted_catalogue(HostPersistedCatalogueQuery value, Done done) {
        if (pending_catalog_ || pending_selection_) {
            done(HostPersistedCatalogueReceipt(
                HostCatalogReceipt{HostCatalogCode::busy, endpoint_configuration_.generation()}));
            return;
        }
        if (value.expected_generation != endpoint_configuration_.generation()) {
            done(HostPersistedCatalogueReceipt(
                HostCatalogReceipt{HostCatalogCode::stale, endpoint_configuration_.generation()}));
            return;
        }
        if (!value.policy.inventory.enabled_only) {
            done(HostPersistedCatalogueReceipt(HostCatalogReceipt{
                HostCatalogCode::invalid, endpoint_configuration_.generation()}));
            return;
        }
        auto compiled =
            compile_persisted(std::exchange(value.policy, {}), value.expected_generation);
        if (std::holds_alternative<HostEndpointPolicyInventory>(compiled)) {
            done(HostPersistedCatalogueReceipt(
                std::get<HostEndpointPolicyInventory>(transfer::move(compiled))));
            return;
        }
        configure_catalog(std::get<HostCatalogUpdate>(transfer::move(compiled)),
                          ff_static::bind_once(
                              [](auto done, HostCatalogReceipt result) {
                                  done(HostPersistedCatalogueReceipt(transfer::move(result)));
                              },
                              transfer::move(done)));
    }
    // Read-only guard for the observed selection and its effective effort.
    // No default repair, settings commit, access or generation is admitted.
    settings::Reply refresh_selection_guard(settings::SelectionView expected,
                                            std::optional<settings::EffortQuery> rules) {
        auto current = selection_.snapshot();
        if (!current || expected.observed != expected.active ||
            current->active != expected.active || current->observed != expected.active ||
            current->effort != expected.effort)
            return {settings::Code::stale};
        if (expected.active ? (!rules || rules->endpoint != *expected.active || rules->persist)
                            : (rules.has_value() || !expected.effort.empty()))
            return {settings::Code::stale};
        auto stored = settings_.read({{settings::Kind::active, {}}});
        if (!stored)
            return stored;
        if (stored.value && !ir::valid_utf8(*stored.value))
            return {settings::Code::invalid};
        if (settings::detail::normalized_active(transfer::move(stored).value) != expected.active)
            return {settings::Code::stale};
        if (!expected.active)
            return {};
        auto effective = settings::resolve_effort(&settings_, *transfer::move(rules));
        if (!effective.storage)
            return std::exchange(effective.storage, {});
        if (!effective.declaration_valid || effective.needs_persistence ||
            effective.effective.value_or("") != expected.effort)
            return {settings::Code::stale};
        return {};
    }
    template <class Done>
    void refresh_persisted_catalogue(HostCatalogueRefreshQuery input, Done done) {
        using Code = HostCatalogueRefreshCode;
        auto generation = endpoint_configuration_.generation();
        HostCatalogueRefreshReceipt out{Code::stale, generation};
        if (pending_catalog_ || pending_selection_) {
            out.code = Code::busy;
            done(transfer::move(out));
            return;
        }
        if (!generation || input.candidate.expected_generation != generation ||
            !input.candidate.policy.inventory.enabled_only) {
            done(transfer::move(out));
            return;
        }
        auto expected = input.expected_active.empty()
                            ? std::nullopt
                            : std::optional<std::string>(input.expected_active);
        auto selected = selection_.snapshot();
        if (!selected || selected->active != expected || selected->observed != selected->active) {
            done(transfer::move(out));
            return;
        }
        project_effort(&*selected);
        auto old_rules = [this, expected]() -> std::optional<settings::EffortQuery> {
            return expected ? endpoint_configuration_.effort_query(*expected, false, {})
                            : std::nullopt;
        };
        auto initial = refresh_selection_guard(*selected, old_rules());
        if (!initial) {
            out.code = Code::settings;
            out.storage.emplace(transfer::move(initial));
            done(transfer::move(out));
            return;
        }
        auto refusal = [this, generation, selected,
                        old_rules](Code code, HostPersistedCatalogueReceipt evidence) {
            HostCatalogueRefreshReceipt out{code, generation};
            // The old catalogue is still authoritative. Verify its admission
            // rather than reporting it ready if another settings writer raced.
            auto guard = refresh_selection_guard(*selected, old_rules());
            out.code = guard ? code : Code::settings;
            out.ready = bool(guard);
            out.catalogue.emplace(transfer::move(evidence));
            out.storage.emplace(transfer::move(guard));
            if (out.ready)
                out.selection.emplace(*selected);
            return out;
        };
        auto compiled = compile_persisted(std::exchange(input.candidate.policy, {}), generation);
        if (std::holds_alternative<HostEndpointPolicyInventory>(compiled)) {
            done(refusal(Code::policy,
                         HostPersistedCatalogueReceipt(
                             std::get<HostEndpointPolicyInventory>(transfer::move(compiled)))));
            return;
        }
        auto candidate = std::get<HostCatalogUpdate>(transfer::move(compiled));
        auto conflict = [generation, refusal, active = input.expected_active] {
            HostCatalogReceipt receipt{HostCatalogCode::replay_conflict, generation};
            receipt.refused.assign(active);
            return refusal(Code::catalogue, HostPersistedCatalogueReceipt(transfer::move(receipt)));
        };
        std::optional<settings::EffortQuery> candidate_rules;
        if (expected) {
            auto active =
                std::ranges::find(candidate.endpoints, *expected, &HostEndpointFacts::endpoint);
            if (active == candidate.endpoints.end() || !active->generation_rules) {
                done(conflict());
                return;
            }
            auto const* rules = &*active->generation_rules;
            candidate_rules.emplace(settings::EffortQuery{*expected,
                                                          active->declared_levels,
                                                          rules->allowed,
                                                          rules->default_level,
                                                          false,
                                                          {}});
        }
        auto guard = refresh_selection_guard(*selected, transfer::move(candidate_rules));
        if (!guard) {
            if (guard.code == settings::Code::stale)
                done(conflict());
            else {
                auto old = refresh_selection_guard(*selected, old_rules());
                out.code = Code::settings;
                out.ready = bool(old);
                out.storage.emplace(transfer::move(guard));
                if (out.ready)
                    out.selection.emplace(std::exchange(*selected, {}));
                done(transfer::move(out));
            }
            return;
        }
        // The existing catalogue publication owns compatibility checks,
        // exact transport retirement and the generation commit.
        configure_catalog(
            transfer::move(candidate),
            ff_static::bind_once(
                [this](auto selected, auto done, HostCatalogReceipt receipt) {
                    HostCatalogueRefreshReceipt out{Code::catalogue, receipt.generation};
                    out.published = receipt.code == HostCatalogCode::ok;
                    auto effect_safe = receipt.code == HostCatalogCode::invalid ||
                                       receipt.code == HostCatalogCode::replay_conflict;
                    out.catalogue.emplace(transfer::move(receipt));
                    auto rules =
                        selected.active
                            ? endpoint_configuration_.effort_query(*selected.active, false, {})
                            : std::nullopt;
                    auto guard = refresh_selection_guard(selected, transfer::move(rules));
                    out.storage.emplace(guard);
                    out.ready = bool(guard) && (out.published || effect_safe);
                    out.code = out.published ? (out.ready ? Code::ok : Code::post_commit)
                                             : (guard ? Code::catalogue : Code::settings);
                    if (out.ready) {
                        project_effort(&selected);
                        out.selection.emplace(transfer::move(selected));
                    }
                    done(transfer::move(out));
                },
                *transfer::move(selected), transfer::move(done)));
    }
    template <class Done>
    void prepare_selection(HostSelectionPrepare input, Done done,
                           std::optional<std::string> commit_timestamp) {
        if (pending_selection_ || pending_catalog_ || !next_selection_ticket_) {
            done(HostSelectionReceipt{HostSelectionCode::busy});
            return;
        }
        if (input.access.input.endpoint.empty() || input.digest.empty() || input.level.empty()) {
            done(HostSelectionReceipt{HostSelectionCode::invalid});
            return;
        }
        if (!endpoint_configuration_.matches(input.access.input.endpoint, input.digest,
                                             input.generation)) {
            done(HostSelectionReceipt{HostSelectionCode::conflict});
            return;
        }
        auto committed = endpoint_configuration_.bound_access(input.access.input.endpoint,
                                                              input.digest, input.generation);
        if (committed && !same_access_source(&input.access, &*committed)) {
            done(HostSelectionReceipt{HostSelectionCode::invalid});
            return;
        }
        if (commit_timestamp &&
            !endpoint_configuration_.selection_level(input.access.input.endpoint, input.level)) {
            done(HostSelectionReceipt{HostSelectionCode::invalid});
            return;
        }
        auto configured = settings_.read({{settings::Kind::active, {}}});
        if (!configured) {
            done(HostSelectionReceipt{.code = HostSelectionCode::storage,
                                      .setting = {.storage = transfer::move(configured)}});
            return;
        }
        if (!selection_.matches_observed(input.expected_active) ||
            settings::detail::normalized_active(transfer::move(configured).value) !=
                input.expected_active) {
            done(HostSelectionReceipt{HostSelectionCode::conflict});
            return;
        }
        pending_selection_.emplace(transfer::move(input));
        user_selected(
            pending_selection_->request.access,
            ff_static::bind_once(
                [this](auto pending_done, auto pending_commit_timestamp,
                       AccessSelectionResult access) noexcept {
                    auto done = transfer::move(pending_done);
                    auto commit_timestamp = transfer::move(pending_commit_timestamp);
                    if (std::holds_alternative<Failure>(access)) {
                        done(fail_selection(HostSelectionCode::effect,
                                            std::get<Failure>(transfer::move(access))));
                        return;
                    }
                    auto disposition = std::get<AccessSelectionDisposition>(access);
                    auto event = disposition == AccessSelectionDisposition::rearmed
                                     ? control::SelectionEffect::access_rearmed
                                 : disposition == AccessSelectionDisposition::no_change
                                     ? control::SelectionEffect::access_no_change
                                     : control::SelectionEffect::access_not_applicable;
                    if (pending_selection_->ledger.settle(event).code !=
                        control::SelectionCode::ok) {
                        done(fail_selection(HostSelectionCode::invalid));
                        return;
                    }
                    pending_selection_->receipt.access_settled = true;
                    pending_selection_->receipt.access_rearmed =
                        disposition == AccessSelectionDisposition::rearmed;
                    auto cleared = keepalive_account({keepalive::Action::clear});
                    if (cleared.code != keepalive::Code::ok) {
                        done(fail_selection(
                            HostSelectionCode::effect,
                            host_failure(FailureKind::unavailable, Extent::not_submitted,
                                         "native selection keepalive account retirement refused")));
                        return;
                    }
                    pending_selection_->receipt.keepalive_cleared = true;
                    auto old = keepalive_->retire();
                    auto retire = ff_static::bind_once(
                        [this](auto done, auto commit_timestamp, CloseResult released) noexcept {
                            if (std::holds_alternative<Failure>(released)) {
                                done(fail_selection(HostSelectionCode::effect,
                                                    std::get<Failure>(transfer::move(released))));
                                return;
                            }
                            activate_endpoint(
                                pending_selection_->request.access.input.endpoint,
                                ff_static::bind_once(
                                    [this](auto done, auto commit_timestamp,
                                           CloseResult retired) noexcept {
                                        if (std::holds_alternative<Failure>(retired)) {
                                            done(fail_selection(
                                                HostSelectionCode::effect,
                                                std::get<Failure>(transfer::move(retired))));
                                            return;
                                        }
                                        if (pending_selection_->ledger
                                                .settle(control::SelectionEffect::retired)
                                                .code != control::SelectionCode::ok) {
                                            done(fail_selection(HostSelectionCode::invalid));
                                            return;
                                        }
                                        pending_selection_->receipt.transport_retired = true;
                                        pending_selection_->receipt.ticket =
                                            next_selection_ticket_++;
                                        if (commit_timestamp) {
                                            auto command = HostSelectionFinish{
                                                pending_selection_->receipt.ticket,
                                                pending_selection_->request.digest,
                                                std::exchange(*commit_timestamp, {}),
                                                pending_selection_->request.generation, false};
                                            done(finish_selection(transfer::move(command)));
                                        } else
                                            done(pending_selection_->receipt);
                                    },
                                    transfer::move(done), transfer::move(commit_timestamp)));
                        },
                        transfer::move(done), transfer::move(commit_timestamp));
                    if (old)
                        invoke(old->service.drop_keepalive({std::exchange(old->ticket, {})}),
                               Extent::not_submitted, transfer::move(retire));
                    else
                        retire(CloseResult(Joined{}));
                },
                transfer::move(done), transfer::move(commit_timestamp)));
    }
    template <class Done> void commit_selection(HostSelectionCommit input, Done done) {
        if (input.timestamp.empty()) {
            done(HostSelectionReceipt{HostSelectionCode::invalid});
            return;
        }
        prepare_selection(std::exchange(input.input, {}), transfer::move(done),
                          std::exchange(input.timestamp, {}));
    }
    template <class Done> void commit_bound_selection(HostBoundSelectionCommit value, Done done) {
        if (pending_selection_ || pending_catalog_) {
            done(HostSelectionReceipt{HostSelectionCode::busy});
            return;
        }
        auto access = endpoint_configuration_.bound_access(value.input.target);
        if (!access) {
            done(HostSelectionReceipt{HostSelectionCode::conflict});
            return;
        }
        commit_selection(
            {{*transfer::move(access), std::exchange(value.input.expected_active, {}),
              std::exchange(value.input.level, {}), std::exchange(value.input.target.digest, {}),
              value.input.target.generation},
             transfer::move(value).timestamp},
            transfer::move(done));
    }
    HostSelectionReceipt finish_selection(HostSelectionFinish input) {
        if (!pending_selection_ || !input.ticket ||
            input.ticket != pending_selection_->receipt.ticket)
            return {HostSelectionCode::invalid};
        if (input.abort)
            return fail_selection(HostSelectionCode::ok);
        if (!endpoint_configuration_.matches(pending_selection_->request.access.input.endpoint,
                                             input.digest, input.generation))
            return fail_selection(HostSelectionCode::conflict);
        auto configured = settings_.read({{settings::Kind::active, {}}});
        if (!configured) {
            settings::SelectionReceipt storage{transfer::move(configured)};
            return fail_selection(HostSelectionCode::storage, {}, transfer::move(storage));
        }
        auto observed = settings::detail::normalized_active(transfer::move(configured).value);
        auto authorized = pending_selection_->ledger.authorize(
            {observed.value_or(""), std::exchange(input.digest, {}), input.generation});
        if (authorized.code != control::SelectionCode::ok)
            return fail_selection(authorized.code == control::SelectionCode::conflict
                                      ? HostSelectionCode::conflict
                                      : HostSelectionCode::invalid);
        auto const* request = &pending_selection_->request;
        auto storage = selection_.commit(
            &settings_, settings::Commit{request->expected_active, request->access.input.endpoint,
                                         request->level, transfer::move(input).timestamp});
        if (!storage.storage || storage.storage.extent != settings::Extent::committed)
            return fail_selection(HostSelectionCode::storage, {}, transfer::move(storage));
        if (storage.view)
            project_effort(&*storage.view);
        auto result =
            pending_selection_->finish(HostSelectionCode::ok, transfer::move(storage), {});
        result.settings_committed = true;
        result.published = true; // durable selection operation has published the view
        if (pending_selection_->ledger.settle(control::SelectionEffect::settings_committed).code !=
                control::SelectionCode::ok ||
            pending_selection_->ledger.settle(control::SelectionEffect::published).code !=
                control::SelectionCode::ok)
            result.code = HostSelectionCode::invalid;
        result.ticket = 0;
        pending_selection_.reset();
        return result;
    }
    template <class Done> void user_selected(HostAccessSelection input, Done done) {
        auto selected =
            registry_.on_user_selected(std::exchange(input.image, {}),
                                       std::exchange(input.input, {}), {{}, {}, {}, secret_port()});
        if (std::holds_alternative<AccessSelectionResult>(selected)) {
            done(std::get<AccessSelectionResult>(transfer::move(selected)));
            return;
        }
        invoke(std::get<BoundInvocation<AccessSelectionResult>>(transfer::move(selected)),
               Extent::not_submitted, transfer::move(done));
    }
    template <class Done> void activate_endpoint(std::string endpoint, Done done) {
        auto services = registry_.settlement_services();
        if (!services) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                          "transport retirement registry unavailable")));
            return;
        }
        auto selected = registry_.bind(transfer::move(endpoint));
        if (selected)
            std::erase_if(services.value, [selected](BoundService service) {
                return selected.same_generation(service);
            });
        retire_transports(std::make_unique<TransportRetirement<Done>>(TransportRetirement<Done>{
            transfer::move(services).value, 0, {}, transfer::move(done)}));
    }
    template <class Done> void retire_cache_turn(RetireCacheTurn input, Done done) {
        if (input.turn.empty()) {
            done(CacheRetireResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "empty cache turn retirement")));
            return;
        }
        auto services = registry_.settlement_services();
        if (!services) {
            done(CacheRetireResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                "cache retirement registry unavailable")));
            return;
        }
        auto free = cache_retirements_.borrow_ro()->available();
        if (!free || next_cache_retirement_ == std::numeric_limits<std::uint64_t>::max()) {
            done(CacheRetireResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                "cache retirement owner slots exhausted")));
            return;
        }
        auto ticket = CacheRetirementTicket{*free, next_cache_retirement_++};
        closed_cache_turns_->insert(&input.turn);
        auto batch =
            std::make_unique<CacheRetirement>(ticket.incarnation, transfer::move(input),
                                              transfer::move(services).value, transfer::move(done));
        cache_retirements_->open(ticket, transfer::move(batch));
        retire_next(ticket);
    }
    template <class Done> void count(HostRequest input, Done done) {
        auto service = registry_.bind(std::exchange(input.endpoint, {}));
        if (!service) {
            done(CountResult(host_failure(FailureKind::closed)));
            return;
        }
        auto decoded = decode_host_request(
            std::exchange(input.request, {}), std::exchange(input.right_batch, {}),
            std::exchange(input.frozen_tools, {}), std::exchange(input.frozen_input, {}),
            std::exchange(input.message_slots, {}), input.resolved_policy,
            std::exchange(input.active_input, {}));
        if (std::holds_alternative<Failure>(decoded)) {
            done(CountResult(std::get<Failure>(transfer::move(decoded))));
            return;
        }
        bool split = std::get<ir::RequestRef>(decoded)->has_prefix();
        invoke(service.count({std::get<ir::RequestRef>(transfer::move(decoded)), input.timeout_ms,
                              CountMode::generation, split}),
               Extent::not_submitted, transfer::move(done));
    }
    template <class Done> void compact(HostCompact input, Done done) {
        auto service = registry_.bind(std::exchange(input.input.endpoint, {}));
        if (!service) {
            done(CompactResult(host_failure(FailureKind::closed)));
            return;
        }
        auto decoded = decode_host_request(
            std::exchange(input.input.request, {}), std::exchange(input.input.right_batch, {}),
            std::exchange(input.input.frozen_tools, {}),
            std::exchange(input.input.frozen_input, {}),
            std::exchange(input.input.message_slots, {}), input.input.resolved_policy,
            std::exchange(input.input.active_input, {}));
        if (std::holds_alternative<Failure>(decoded)) {
            done(CompactResult(std::get<Failure>(transfer::move(decoded))));
            return;
        }
        bool split = std::get<ir::RequestRef>(decoded)->has_prefix();
        invoke(service.compact({std::get<ir::RequestRef>(transfer::move(decoded)), input.target,
                                input.input.timeout_ms, split}),
               Extent::not_submitted, transfer::move(done));
    }
    template <class Done> void drain(Done done) {
        if (paid_work_) {
            if (paid_drain_) {
                done(RegistryJoin{{RegistryCode::invariant}});
                return;
            }
            paid_work_->stop = true;
            paid_drain_.emplace(Task{ff_static::bind_once(
                [this](auto done) noexcept { this->drain(transfer::move(done)); },
                transfer::move(done))});
            return;
        }
        if (drain_) {
            done(RegistryJoin{{RegistryCode::invariant}});
            return;
        }
        auto completion = std::make_unique<Drain>(transfer::move(done));
        drain_.reset(completion.release());
        abandon_keepalive();
        (void)registry_.shutdown();
        delays_.drain([this]() {
            drain_->ids.emplace(streams_.borrow_ro()->open_ids());
            advance();
        });
    }
};
class ModelHostLane {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    uv_loop_t loop_{};
    uv_thread_t thread_{};
    std::binary_semaphore ready_{0};
    std::optional<Executor> ff_;
    // The FF loop owns host state and retires this one callback lineage
    // after the last libuv completion. No caller carries a raw state pointer.
    class StatePort {
        using Writer = lease::access::exclusive_access<ModelHostState>;
        std::unique_ptr<Writer> const writer_;

      public:
        explicit StatePort(Writer host) : writer_(std::make_unique<Writer>(transfer::move(host))) {}
        // All callers are on the FF owner loop. Borrow the sole writer for this
        // expression only. Its checked write arrow cannot be confused with a
        // model pointer or the lifetime of the independently leased mailbox.
        [[nodiscard]] auto write() const noexcept -> decltype(writer_->operator->()) {
            return writer_->operator->();
        }
    };
    using StateAccess = lease::access::shared_access<StatePort const>;
    std::optional<StateAccess> state_;

    std::size_t capacity_;
    // Legacy blocking edge retains a bounded inline pool. Size it from
    // the actual largest catalogue preparation value, not a hidden heap.
    ::pal::native_v1::detail::BlockingReplies<256, std::max<std::size_t>(
                                                       2048, sizeof(HostCataloguePrepared))>
        replies_;
    HostInit init_{};
    bool started_ = false;
    ::pal::native_v1::detail::Notification admission_closed_;
    using PollIndex = std::map<std::uint64_t, std::unique_ptr<AsyncObservation>>;
    ThreadAffinity consumer_;
    struct PollDirectory {
        PollIndex values;
        PollIndex detach() {
            return std::exchange(values, {});
        }
        void insert(PollIndex::node_type node) {
            if (!values.insert(transfer::move(node)).inserted)
                host_invariant("native model poll identity reused");
        }
        std::pair<PollAdmission, std::optional<AsyncObservation::Producer>>
        admit(HostNumber number) noexcept {
            auto found = values.find(number.value);
            if (found == values.end())
                return {PollAdmission{{PollCode::missing}}, {}};
            auto admitted = found->second->preview();
            if (!admitted.status)
                return {admitted, {}};
            if (!found->second->admit(admitted.ticket))
                host_invariant("native model poll credit changed");
            return {admitted, found->second->producer(admitted.ticket)};
        }
        void refuse(HostNumber number, PollTicket ticket) noexcept {
            auto found = values.find(number.value);
            if (found == values.end() || !found->second->refuse(ticket))
                host_invariant("native model poll refusal credit changed");
        }
        ObservedPoll take(PollKey key) noexcept {
            auto found = values.find(key.stream.value);
            if (found == values.end())
                return {{PollCode::missing}};
            return found->second->take_observed(key.ticket);
        }
        std::pair<PollStatus, std::unique_ptr<AsyncObservation>>
        retire(HostNumber number) noexcept {
            auto found = values.find(number.value);
            if (found == values.end())
                return {PollStatus{PollCode::missing}, nullptr};
            auto closed = found->second->close();
            if (!closed)
                return {closed, nullptr};
            auto channel = std::exchange(found->second, {});
            values.erase(found);
            return {closed, transfer::move(channel)};
        }
    };
    PollDirectory polls_state_;
    lease::access::exclusive_access<PollDirectory> polls_ = lease::access::make_rw(polls_state_);

    using NativeChannel = AsyncChannel<ModelAsyncResult>;
    // Lazily provision a bounded set of persistent operation channels. The
    // consumer owns each channel; the FF producer retains only its ticketed
    // port until it has release-published its final access.
    std::array<std::unique_ptr<NativeChannel>, 128> native_operations_;
    std::uint64_t native_owner_id_ = 0; // published once by ready_
    ::pal::native_v1::detail::Notification native_operations_used_;
    bool on_consumer() const noexcept {
        return consumer_.here();
    }
    // Closed entries whose notification raced the producer's final access
    // remain exclusively owned here and are reclaimed without waiting.
    std::vector<std::unique_ptr<AsyncObservation>> retired_polls_;
    void collect_retired_polls() noexcept {
        std::erase_if(retired_polls_, std::mem_fn(&AsyncObservation::reclaimable));
    }
    static void entry(ModelHostLane* lane) noexcept {
        lane->run();
    }
    void run() noexcept {
        auto owner = RecoveryOwnerId::mint();
        if (!owner) {
            init_.code = HostInitCode::identity;
            init_.system = UV_EOVERFLOW;
            ready_.release();
            return;
        }
        if (auto error = uv_loop_init(&loop_); error) {
            init_.code = HostInitCode::loop;
            init_.system = error;
            ready_.release();
            return;
        }
        ff_.emplace(std::nothrow, &loop_, capacity_ * 2 + 16, 16);
        if (ff_->error()) {
            init_.code = HostInitCode::executor;
            init_.system = ff_->error();
            ff_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        native_owner_id_ = owner->value();
        {
            ModelHostState host(&loop_, &*ff_, capacity_, *owner);
            StatePort port(lease::access::make_rw(host));
            state_.emplace(lease::access::make_ro(std::as_const(port)));
            init_.code = HostInitCode::ok;
            init_.system = 0;
            ready_.release();
            (void)uv_run(&loop_, UV_RUN_DEFAULT);
            state_.reset();
        }
        if (uv_loop_close(&loop_))
            std::fputs("native model FF loop did not join\n", stderr);
    }
    template <class R, class Input, class Call>
    R submit(Input input, Call call, R unavailable, R full) noexcept {
        return wait<R>(ff_static::bind_once(
                           [](auto pending, auto call, StateAccess access, auto done) {
                               call(transfer::move(access), transfer::move(pending),
                                    transfer::move(done));
                           },
                           transfer::move(input), transfer::move(call)),
                       transfer::move(unavailable), transfer::move(full), false);
    }
    template <class R, class F> R wait(F fn, R unavailable, R full, bool drain) noexcept {
        if (!init_ || (!drain && admission_closed_.sent()))
            return unavailable;
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return full;
        Task task{ff_static::bind_once(
            [this, ticket = *ticket](auto fn) noexcept {
                (*state_)->write()->collect();
                fn(*state_, [this, ticket](R value) noexcept {
                    replies_.complete(ticket, transfer::move(value));
                });
            },
            transfer::move(fn))};
        if (ff_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return full;
        }
        return replies_.template take<R>(*ticket);
    }

  public:
    explicit ModelHostLane(std::size_t capacity)
        : capacity_(capacity), replies_(capacity && capacity <= 128 ? capacity + 2 : 0) {
        if (!capacity_ || capacity_ > 128) {
            init_.code = HostInitCode::executor;
            init_.system = UV_EINVAL;
            return;
        }
        if (auto error = interop::start_thread<ModelHostLane, entry>(&thread_, this); error) {
            init_.code = HostInitCode::thread;
            init_.system = error;
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    ModelHostLane() : ModelHostLane(16) {}

    ModelHostLane(ModelHostLane const&) = delete;
    ModelHostLane& operator=(ModelHostLane const&) = delete;
    ~ModelHostLane() {
        admission_closed_.notify();
        if (started_) {
            if (init_) {
                auto joined = wait<RegistryJoin>(
                    [](StateAccess state, auto done) {
                        state->write()->drain(transfer::move(done));
                    },
                    {{RegistryCode::closed}}, {{RegistryCode::capacity}}, true);
                if (joined.status.code == RegistryCode::capacity)
                    host_invariant("native model host could not admit its final drain");
                if (!joined)
                    std::fputs("native model host: unjoined generation quarantined\n", stderr);
                ff_->close();
            }
            if (uv_thread_join(&thread_))
                host_invariant("native model host thread join failed");
            if (on_consumer()) {
                for (auto channel = native_operations_.begin(); channel != native_operations_.end();
                     ++channel) {
                    if (!*channel)
                        continue;
                    auto disposition = (*channel)->after_producer_join();
                    if (disposition == PollRetire::abandoned)
                        std::fputs(
                            "native model host: abandoned native operation receipt after producer join\n",
                            stderr);
                    else if (disposition == PollRetire::unresolved)
                        std::fputs(
                            "native model host: missing native operation receipt after producer join\n",
                            stderr);
                }
                auto channels = polls_->detach();
                for (auto item = channels.cbegin(); item != channels.cend(); ++item) {
                    auto disposition = item->second->after_producer_join();
                    if (disposition == PollRetire::abandoned)
                        std::fputs(
                            "native model host: abandoned poll receipt after producer join\n",
                            stderr);
                    else if (disposition == PollRetire::unresolved)
                        std::fputs(
                            "native model host: missing abandoned poll receipt after producer join\n",
                            stderr);
                }
            } else {
                // The native producer has joined; no owner access is attempted
                // from a foreign consumer thread during object destruction.
                std::fputs("native model host: consumer destroyed off its owner thread\n", stderr);
            }
        }
    }
    HostInit status() const noexcept {
        return init_;
    }
    // Native consumer-lane operations never enter BlockingReplies. Semantic
    // refusals are terminal typed values; queue/admission refusals have no
    // operation receipt and no work was submitted.
    ModelAsyncOpened begin_native_async(ModelAsyncInput input) noexcept {
        if (!on_consumer())
            return {{PollCode::wrong_owner}};
        if (!init_ || admission_closed_.sent())
            return {{PollCode::unavailable}};
        for (std::size_t i = 0; i < capacity_; ++i) {
            auto* channel = &native_operations_[i];
            if (!*channel) {
                channel->reset(storage::try_owner<NativeChannel>().release());
                if (!*channel)
                    return {{PollCode::unavailable}};
                auto opened = (*channel)->opened();
                if (!opened.status) {
                    channel->reset();
                    return {opened.status};
                }
                native_operations_used_.notify();
            }
            if (!(*channel)->reusable())
                continue;
            auto admitted = (*channel)->preview();
            if (!admitted.status || !(*channel)->admit(admitted.ticket))
                host_invariant("native model operation credit changed");
            auto producer = (*channel)->producer(admitted.ticket);
            Task task{ff_static::bind_once(
                [this, producer](auto pending) noexcept {
                    (*state_)->write()->collect();
                    std::visit(
                        [this, producer](auto value) {
                            using Input = decltype(value);
                            if constexpr (std::is_same_v<Input, HostCataloguePreparation>)
                                prepare_catalogue_on_lane(
                                    *state_, transfer::move(value),
                                    [producer](HostCataloguePrepared result) noexcept {
                                        producer.complete(ModelAsyncResult(
                                            std::in_place_type<HostCataloguePrepared>,
                                            transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, RetainedGenerate>)
                                generate_retained_on_lane(
                                    *state_, transfer::move(value),
                                    [producer](HostGenerateResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<HostGenerateResult>,
                                                             transfer::move(result)));
                                    },
                                    GenerationAccounting::none, false, {});
                            else if constexpr (std::is_same_v<Input, BoundRetainedGenerate>)
                                generate_bound_on_lane(
                                    *state_, transfer::move(value),
                                    [producer](HostGenerateResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<HostGenerateResult>,
                                                             transfer::move(result)));
                                    },
                                    GenerationAccounting::none, GenerationPurpose::conversation,
                                    false, {}, {});
                            else if constexpr (std::is_same_v<Input, BoundHumanGenerate>)
                                generate_human_on_lane(
                                    *state_, transfer::move(value),
                                    [producer](HostGenerateResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<HostGenerateResult>,
                                                             transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, BoundRetainedCount>)
                                open_bound_count_on_lane(
                                    *state_, transfer::move(value),
                                    [producer](HostBudgetOpening result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<HostBudgetOpening>,
                                                             transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, PaidHeartbeat>)
                                (*state_)->write()->run_paid_heartbeat(
                                    transfer::move(value),
                                    [producer](PaidHeartbeatReceipt result) noexcept {
                                        producer.complete(ModelAsyncResult(
                                            std::in_place_type<PaidHeartbeatReceipt>,
                                            transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, PaidHeartbeatCancel>)
                                producer.complete(
                                    ModelAsyncResult(std::in_place_type<PaidHeartbeatCancelReceipt>,
                                                     (*state_)->write()->cancel_paid_heartbeat(
                                                         transfer::move(value))));
                            else if constexpr (std::is_same_v<Input, RetireCacheTurn>)
                                (*state_)->write()->retire_cache_turn(
                                    transfer::move(value), [producer](CacheRetireResult result) {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<CacheRetireResult>,
                                                             transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, AsyncHumanClose>)
                                (*state_)->write()->close_human(
                                    value.stream, value.retain_cache,
                                    ff_static::bind_once(
                                        [producer, debug = value.prompt_debug,
                                         extent = value.extent, opaque = value.opaque_outcome](
                                            auto response, auto id,
                                            HumanCloseReceipt result) noexcept {
                                            if (debug)
                                                result.debug_failure =
                                                    opaque
                                                        ? human_debug::opaque_outcome(
                                                              *opaque, extent, transfer::move(id))
                                                        : human_debug::outcome(
                                                              transfer::move(response), extent,
                                                              transfer::move(id));
                                            producer.complete(ModelAsyncResult(
                                                std::in_place_type<HumanCloseReceipt>,
                                                transfer::move(result)));
                                        },
                                        std::exchange(value.response, {}),
                                        std::exchange(value.response_id, {})));
                            else if constexpr (std::is_same_v<Input, BoundOpaqueAdvance>)
                                (*state_)->write()->advance_bound_opaque(
                                    transfer::move(value),
                                    [producer](CompactProgramResult result) noexcept {
                                        producer.complete(ModelAsyncResult(
                                            std::in_place_type<CompactProgramResult>,
                                            transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, compact::Finish>)
                                producer.complete(ModelAsyncResult(
                                    std::in_place_type<compact::FailureDisposition>,
                                    (*state_)->write()->finish_compact(value)));
                            else if constexpr (std::is_same_v<Input, AsyncObserve>)
                                (*state_)->write()->next_observed(
                                    value.stream,
                                    [producer](Observed result) noexcept {
                                        producer.complete(ModelAsyncResult(
                                            std::in_place_type<Observed>, transfer::move(result)));
                                    },
                                    value.logical_poll);
                            else if constexpr (std::is_same_v<Input, AsyncCancel>)
                                (*state_)->write()->cancel(
                                    value.stream, [producer](CancelResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<CancelResult>,
                                                             transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, AsyncClose>)
                                (*state_)->write()->close(
                                    value.stream,
                                    [producer](CloseResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<CloseResult>,
                                                             transfer::move(result)));
                                    },
                                    GenerationDisposition::discard, true);
                            else if constexpr (std::is_same_v<Input, AsyncAccept>)
                                (*state_)->write()->accept_stream(
                                    value.stream, [producer](CloseResult result) noexcept {
                                        producer.complete(
                                            ModelAsyncResult(std::in_place_type<CloseResult>,
                                                             transfer::move(result)));
                                    });
                            else if constexpr (std::is_same_v<Input, ModelControlInput>)
                                control_on_lane(*state_, transfer::move(value),
                                                [producer](ModelControlResult result) noexcept {
                                                    producer.complete(ModelAsyncResult(
                                                        std::in_place_type<ModelControlResult>,
                                                        transfer::move(result)));
                                                });
                        },
                        transfer::move(pending));
                },
                transfer::move(input))};
            if (ff_->try_dispatch_batch(&task, 1) != 1) {
                if (!(*channel)->refuse(admitted.ticket))
                    host_invariant("native model operation refusal credit changed");
                return {{PollCode::refused}};
            }
            return {{}, {native_owner_id_, i, admitted.ticket}, (*channel)->opened().fd};
        }
        return {{PollCode::overflow}};
    }
    ModelAsyncTaken take_native_async(ModelAsyncTicket ticket) noexcept {
        if (!on_consumer())
            return {{PollCode::wrong_owner}};
        if (ticket.owner != native_owner_id_ || !ticket.owner)
            return {{PollCode::stale}};
        if (ticket.slot >= native_operations_.size() || !native_operations_[ticket.slot])
            return {{PollCode::missing}};
        auto result = native_operations_[ticket.slot]->take_value(ticket.operation);
        return {result.status, std::exchange(result.value, {})};
    }
    PollAdmission begin_poll(HostNumber number, bool presentation) noexcept {
        if (!on_consumer())
            return {{PollCode::wrong_owner}};
        if (!init_ || admission_closed_.sent())
            return {{PollCode::unavailable}};
        collect_retired_polls();
        // Reserve the consumer credit before FF admission. The capability
        // only submits to the stable SPSC channel, not the consumer registry.
        auto admission = polls_->admit(number);
        auto admitted = admission.first;
        if (!admitted.status)
            return admitted;
        auto producer = *admission.second;
        Task task{[this, producer, number, presentation]() noexcept {
            (*state_)->write()->collect();
            if (presentation) {
                (*state_)->write()->next_presentation(number, producer);
                return;
            }
            (*state_)->write()->next_observed(
                number,
                [producer](Observed value) noexcept { producer.complete(transfer::move(value)); },
                true);
        }};
        if (ff_->try_dispatch_batch(&task, 1) != 1) {
            polls_->refuse(number, admitted.ticket);
            return {{PollCode::refused}};
        }
        return admitted;
    }
    PollAdmission begin_poll(HostNumber number) noexcept {
        return begin_poll(number, false);
    }
    PollAdmission begin_presentation_poll(HostNumber number) noexcept {
        return begin_poll(number, true);
    }
    PollTaken take_poll(PollKey key) noexcept {
        return take_observed_poll(key).raw();
    }
    ObservedPoll take_observed_poll(PollKey key) noexcept {
        if (!on_consumer())
            return {{PollCode::wrong_owner}};
        collect_retired_polls();
        return polls_->take(key);
    }
    PollStatus close_poll(HostNumber number) noexcept {
        if (!on_consumer())
            return {PollCode::wrong_owner};
        collect_retired_polls();
        auto retired = polls_->retire(number);
        if (retired.second && !retired.second->reclaimable())
            retired_polls_.push_back(std::exchange(retired.second, {}));
        return retired.first;
    }
    LeftReceipt prepare_left(LeftUpdate value) noexcept {
        return submit<LeftReceipt>(transfer::move(value),
                                   [](StateAccess state, auto value, auto done) {
                                       done(state->write()->prepare_left(transfer::move(value)));
                                   },
                                   {LeftCode::stale, "native model host closed"},
                                   {LeftCode::capacity, "native model host queue full"});
    }
    LeftReceipt synchronize_left(LeftSync value) noexcept {
        return submit<LeftReceipt>(transfer::move(value),
                                   [](StateAccess state, auto value, auto done) {
                                       done(
                                           state->write()->synchronize_left(transfer::move(value)));
                                   },
                                   {LeftCode::stale, "native model host closed"},
                                   {LeftCode::capacity, "native model host queue full"});
    }
    budget::Reply measure_budget(budget::Input value) noexcept {
        return submit<budget::Reply>(transfer::move(value),
                                     [](StateAccess state, auto value, auto done) {
                                         done(
                                             state->write()->measure_budget(transfer::move(value)));
                                     },
                                     {budget::Code::closed, "native model host closed"},
                                     {budget::Code::capacity, "native model host queue full"});
    }
    budget::SwitchAssessmentReply measure_switch_advice(budget::SwitchAssessment value) noexcept {
        return submit<budget::SwitchAssessmentReply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->measure_switch_advice(transfer::move(value), {}, {}));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    budget::CountPlan plan_count_request(budget::PlanningInput input) noexcept {
        return plan_request(transfer::move(input), false, false).budget.count;
    }
    budget::GenerationBudget plan_generation_budget(budget::PlanningInput input) noexcept {
        return plan_request(transfer::move(input), true, false).budget;
    }

    budget::PreparedGeneration prepare_generation(budget::PrepareGeneration input) noexcept {
        return plan_request(std::exchange(input.budget, {}), input.retain_usage, true);
    }

    HostCatalogueSwitchReceipt assess_catalogue_switch(HostCatalogueSwitchQuery input) noexcept {
        return submit<HostCatalogueSwitchReceipt>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                assess_catalogue_switch_on_lane(state, transfer::move(input), transfer::move(done));
            },
            {{HostCatalogCode::closed}}, {{HostCatalogCode::busy}});
    }

  private:
    static void apply_policy(ir::Policy* target, ir::ResolvedPolicy resolved) noexcept {
        target->max_output_tokens = resolved.max_output_tokens;
        if (resolved.thinking_level)
            target->thinking_level.emplace(*resolved.thinking_level);
        else
            target->thinking_level.reset();
        if (resolved.thinking_budget_tokens)
            target->thinking_budget_tokens.emplace(*resolved.thinking_budget_tokens);
        else
            target->thinking_budget_tokens.reset();
        target->thinking_selection = resolved.thinking_selection;
        if (resolved.reasoning_context)
            target->reasoning_context.emplace(*resolved.reasoning_context);
        else
            target->reasoning_context.reset();
    }
    template <class Done>
    static void assess_catalogue_switch_on_lane(StateAccess state, HostCatalogueSwitchQuery input,
                                                Done done) {
        auto unbound = [](budget::Input const* value) {
            auto* guard = std::get_if<std::string>(&value->replay_policy);
            auto* scope = std::get_if<std::string>(&value->boundary);
            return value->key.scope.empty() && scope && scope->empty() && guard && guard->empty() &&
                   !value->resolved_policy &&
                   (!value->surface || !value->surface->policy.max_output_tokens) &&
                   !value->generation_call;
        };
        if (input.policy.persist || input.policy.authorized_output_ceiling ||
            !input.history.limits.catalogue_owned || input.history.limits.verify ||
            input.history.request.key.endpoint != input.policy.endpoint ||
            !unbound(&input.history.request) ||
            (input.fixed &&
             (input.fixed->key.endpoint != input.policy.endpoint || !unbound(&*input.fixed))) ||
            (!input.fixed &&
             (input.handoff || input.incompatible || input.history.request.preamble != "[]" ||
              !input.history.request.stable.empty() || input.history.request.right_batch ||
              input.history.request.frozen_input || input.history.request.active_input))) {
            done(HostCatalogueSwitchReceipt{{HostCatalogCode::invalid}});
            return;
        }
        auto admission = state->write()->compile_catalog_policy(std::exchange(input.policy, {}));
        if (admission.code != HostCatalogCode::ok || !admission.storage ||
            admission.result.decision.code != policy::Code::ok) {
            done(HostCatalogueSwitchReceipt{transfer::move(admission)});
            return;
        }
        if (!admission.result.resolved || !admission.replay_pin ||
            !admission.replay_pin->policy()->history) {
            done(HostCatalogueSwitchReceipt{{HostCatalogCode::invalid}});
            return;
        }
        auto resolved = *admission.result.resolved;
        auto const* declared = &*admission.replay_pin->policy();
        auto bound_model = declared->catalog && state->write()->bound_mount(*declared->catalog)
                               ? std::optional<std::string>(declared->target.model)
                               : std::nullopt;
        auto bind = [resolved, bound_model = transfer::move(bound_model)](budget::Input* request) {
            if (!request->surface) {
                request->resolved_policy.emplace(resolved);
                return;
            }
            if (bound_model)
                request->surface->model_hint.emplace(*bound_model);
            auto* target = &request->surface->policy;
            apply_policy(target, resolved);
        };
        bind(&input.history.request);
        auto pin = *admission.replay_pin;
        auto source = state->write()->active_catalogue_model();
        auto target = pin.policy()->target.model;
        if (!input.fixed) {
            auto result = assess_materialized_switch(state, std::exchange(input.history, {}),
                                                     transfer::move(pin), transfer::move(source),
                                                     transfer::move(target));
            done(HostCatalogueSwitchReceipt{transfer::move(admission), transfer::move(result)});
            return;
        }
        bind(&*input.fixed);
        auto checked =
            input.history
                .request; // immutable pins; detached switch view, never a generation permit
        input.history.request.key.scope.assign("pal:control:model-switch:history");
        input.history.request.replay_policy.emplace<replay::GuardUse>(
            replay::GuardUse{pin, false, true, std::nullopt});
        checked.replay_policy.emplace<replay::GuardUse>(
            replay::GuardUse{pin, true, false, pin.policy()->history});
        input.fixed->replay_policy.emplace<replay::GuardUse>(
            replay::GuardUse{pin, false, false, pin.policy()->history});
        measure_planned(state, std::exchange(input.history, {}), false, false,
                        ff_static::bind_once(
                            [state, source = transfer::move(source), handoff = input.handoff,
                             incompatible = input.incompatible](
                                auto admission, auto checked, auto fixed, auto target, auto done,
                                budget::PreparedGeneration prepared) {
                                auto const* plan = &prepared.budget.count.plan;
                                if (!plan->measured) {
                                    done(HostCatalogueSwitchReceipt{
                                        transfer::move(admission),
                                        budget::SwitchAssessmentReply{plan->measured.code,
                                                                      plan->measured.diagnostic}});
                                    return;
                                }
                                if (!plan->policy.admission || plan->policy.terms) {
                                    done(HostCatalogueSwitchReceipt{
                                        transfer::move(admission),
                                        budget::SwitchAssessmentReply{
                                            budget::Code::invalid,
                                            "native switch budget omitted local verdict"}});
                                    return;
                                }
                                auto advice = *plan->policy.admission;
                                auto result = state->write()->measure_switch_advice(
                                    {transfer::move(checked),
                                     transfer::move(fixed),
                                     {source.value_or(""), transfer::move(target), bool(source),
                                      handoff, incompatible, advice.compact_required,
                                      plan->policy.target, 0, advice.basis.reserved_output}},
                                    {}, {});
                                done(HostCatalogueSwitchReceipt{transfer::move(admission),
                                                                transfer::move(result)});
                            },
                            transfer::move(admission), transfer::move(checked),
                            *std::exchange(input.fixed, std::nullopt), transfer::move(target),
                            transfer::move(done)),
                        {});
    }
    template <class Done>
    static void control_on_lane(StateAccess state, ModelControlInput input, Done done) {
        std::visit(
            ff_static::bind_once(
                [state](auto done, auto value) {
                    using Input = decltype(value);
                    if constexpr (std::is_same_v<Input, settings::Configure>)
                        done(ModelControlResult(state->write()->apply_settings(
                            settings::Command(transfer::move(value)))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueSettingsQuery>)
                        done(ModelControlResult(
                            state->write()->capture_catalogue_settings(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueViewQuery>)
                        done(ModelControlResult(
                            state->write()->read_catalogue_view(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostTextEndpointQuery>)
                        done(ModelControlResult(
                            state->write()->capture_text_endpoint(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueRouteQuery>)
                        done(ModelControlResult(
                            state->write()->read_catalogue_binding(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueEffortRead>)
                        done(ModelControlResult(
                            state->write()->read_catalogue_effort(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueEffortCommit>)
                        done(ModelControlResult(
                            state->write()->write_catalogue_effort(transfer::move(value))));
                    else if constexpr (std::is_same_v<
                                           Input,
                                           ::pal::native_v1::model::cache_configuration::Command>)
                        done(ModelControlResult(
                            state->write()->configure_cache_observed(transfer::move(value))));
                    else if constexpr (std::is_same_v<Input, HostCatalogueSwitchQuery>)
                        assess_catalogue_switch_on_lane(
                            state, transfer::move(value),
                            ff_static::bind_once(
                                [](auto done, HostCatalogueSwitchReceipt result) {
                                    done(ModelControlResult(transfer::move(result)));
                                },
                                transfer::move(done)));
                    else if constexpr (std::is_same_v<Input, HostSelectionCommit>)
                        state->write()->commit_selection(
                            transfer::move(value),
                            ff_static::bind_once(
                                [](auto done, HostSelectionReceipt result) {
                                    done(ModelControlResult(transfer::move(result)));
                                },
                                transfer::move(done)));
                    else if constexpr (std::is_same_v<Input, HostBoundSelectionCommit>)
                        state->write()->commit_bound_selection(
                            transfer::move(value),
                            ff_static::bind_once(
                                [](auto done, HostSelectionReceipt result) {
                                    done(ModelControlResult(transfer::move(result)));
                                },
                                transfer::move(done)));
                    else if constexpr (std::is_same_v<Input, HostCatalogueRefreshQuery>)
                        state->write()->refresh_persisted_catalogue(
                            transfer::move(value),
                            ff_static::bind_once(
                                [](auto done, HostCatalogueRefreshReceipt result) {
                                    done(ModelControlResult(transfer::move(result)));
                                },
                                transfer::move(done)));
                },
                transfer::move(done)),
            transfer::move(input));
    }
    struct CompactProjection {
        ir::FrozenInput semantic, opaque;
        std::optional<HostPortableHandoff> handoff;
        ir::FrozenInput successor;
        std::optional<budget::PaidHotCompact> hot;
    };
    template <class Done>
    static void prepare_catalogue_on_lane(StateAccess state, HostCataloguePreparation input,
                                          Done done) {
        auto* request = &input.budget.request;
        auto* empty_guard = std::get_if<std::string>(&request->replay_policy);
        auto* profile = std::get_if<budget::BoundaryProfile>(&request->boundary);
        if (((input.semantic_checkpoint || input.opaque_checkpoint) && input.policy.persist) ||
            (input.semantic_checkpoint && input.opaque_checkpoint) ||
            (input.portable_handoff && !input.semantic_checkpoint) ||
            (input.opaque_successor && !input.opaque_checkpoint) ||
            (input.hot_compact && (!input.semantic_checkpoint || input.portable_handoff ||
                                   input.budget.limits.verify)) ||
            request->key.endpoint != input.policy.endpoint ||
            !input.budget.limits.catalogue_owned || !empty_guard || !empty_guard->empty() ||
            request->resolved_policy ||
            (request->surface && request->surface->policy.max_output_tokens) ||
            (profile && (profile->generation != input.policy.generation ||
                         profile->configuration != input.policy.digest)) ||
            (input.compact &&
             (!input.retain_input || input.retain_usage || input.budget.limits.verify)) ||
            (input.generation_call.value &&
             (!input.retain_input || input.compact ||
              !state->write()->can_prepare_generation_call(
                  input.generation_call, input.policy.endpoint, input.policy.generation)))) {
            done(HostCataloguePrepared{{HostCatalogCode::invalid}});
            return;
        }
        if (input.require_active_route) {
            auto route =
                state->write()->select_catalogue_route({input.policy.generation, {}, false});
            if (route.code != HostCatalogCode::ok ||
                route.endpoint != std::optional<std::string>(input.policy.endpoint)) {
                done(HostCataloguePrepared{
                    {route.code == HostCatalogCode::ok ? HostCatalogCode::stale : route.code}});
                return;
            }
        }
        request->generation_call = input.generation_call.value;
        auto admission = state->write()->compile_catalog_policy(std::exchange(input.policy, {}));
        if (admission.code != HostCatalogCode::ok || !admission.storage ||
            admission.result.decision.code != policy::Code::ok) {
            done(HostCataloguePrepared{transfer::move(admission)});
            return;
        }
        if (!admission.result.resolved || !admission.replay_pin ||
            (input.check_history && !admission.replay_pin->policy()->history)) {
            done(HostCataloguePrepared{{HostCatalogCode::invalid}});
            return;
        }
        if (input.semantic_checkpoint || input.opaque_checkpoint) {
            auto issue = replay::compact_source_issue(request->frozen_input);
            if (!issue.empty()) {
                done(
                    HostCataloguePrepared{{HostCatalogCode::invalid},
                                          {},
                                          {0},
                                          host_failure(FailureKind::invalid_request,
                                                       Extent::not_submitted, std::string(issue))});
                return;
            }
        }

        if (input.semantic_checkpoint) {
            auto const* policy = &*admission.replay_pin->policy();
            auto route =
                policy->catalog ? state->write()->compact_route(*policy->catalog) : std::nullopt;
            auto handoff =
                input.portable_handoff && policy->catalog &&
                state->write()->valid_handoff(&*policy->catalog, &*input.portable_handoff);
            if (input.hot_compact) {
                auto checked =
                    policy->catalog
                        ? state->write()->check_hot_compact(*input.hot_compact, *policy->catalog)
                        : budget::PaidHotCompactCheck::stale;
                if (checked != budget::PaidHotCompactCheck::ok) {
                    done(HostCataloguePrepared{{HostCatalogCode::stale}, {}, {0}, {}, checked});
                    return;
                }
            }
            if (!route ||
                (route->mode != HostCompactMode::semantic_checkpoint && !handoff &&
                 !input.hot_compact) ||
                (input.portable_handoff && !handoff) || !input.require_active_route ||
                !input.retain_input || input.retain_usage || !input.check_route ||
                !input.check_history || input.compact || input.generation_call.value ||
                !request->frozen_input || request->active_input || request->right_batch ||
                !request->stable.empty() || !request->right.empty() || request->preamble != "[]" ||
                !request->surface ||
                !valid_compact_tools(&request->frozen_tools,
                                     request->surface->policy.tool_choice) ||
                (input.hot_compact ? request->key.scope != "pal:resident"
                                   : !request->key.scope.starts_with("compact:")) ||
                request->surface->logical_scope_id != request->key.scope ||
                !request->surface->request_instructions.empty()) {
                done(HostCataloguePrepared{{HostCatalogCode::invalid}});
                return;
            }
            auto visible = route->visible_tokens;
            if (input.portable_handoff && input.portable_handoff->history_budget)
                visible = std::min(visible, std::max<std::uint64_t>(
                                                1, input.portable_handoff->history_budget / 2));
            if (!state->write()->bound_semantic_output(*policy->catalog, visible,
                                                       input.budget.limits.safety_margin,
                                                       &admission.result)) {
                done(HostCataloguePrepared{{HostCatalogCode::invalid},
                                           {},
                                           {0},
                                           host_failure(FailureKind::invalid_request,
                                                        Extent::not_submitted,
                                                        "invalid semantic compact output budget")});
                return;
            }
        }

        if (input.opaque_checkpoint) {
            auto const* policy = &*admission.replay_pin->policy();
            auto route =
                policy->catalog ? state->write()->compact_route(*policy->catalog) : std::nullopt;
            if (!route || route->mode != HostCompactMode::opaque_window ||
                !input.require_active_route || !input.retain_input || input.retain_usage ||
                !input.check_route || !input.check_history || input.compact ||
                input.generation_call.value || !request->frozen_input || request->active_input ||
                request->right_batch ||
                (request->frozen_tools &&
                 (!route->retain_tools || !request->frozen_tools->unique_names)) ||
                !request->stable.empty() || !request->right.empty() || request->preamble != "[]" ||
                !request->surface ||
                !valid_compact_tools(&request->frozen_tools,
                                     request->surface->policy.tool_choice) ||
                !request->key.scope.starts_with("compact:") ||
                request->surface->logical_scope_id != request->key.scope ||
                !request->surface->request_instructions.empty() ||
                !request->surface->suffix.empty() || input.budget.limits.verify ||
                !input.budget.limits.compact ||
                !replay::ordinary_successor_layout(input.opaque_successor, policy->history)) {
                done(HostCataloguePrepared{{HostCatalogCode::invalid}});
                return;
            }

            // The committed configuration digest includes assembly/strategy
            // image revisions. It replaces the former Python adapter identity.
            input.compact.emplace(CatalogueCompactIntent{
                false, false,
                compact::MarkerRoute{policy->target.model, policy->origin,
                                     "native-assembly.v1:" + policy->catalog->digest,
                                     compact::native_decimal_ranges(), policy->target.shape}});
        }
        auto resolved = *admission.result.resolved;
        request->replay_policy.emplace<replay::GuardUse>(replay::GuardUse{
            *admission.replay_pin, input.check_route, true,
            input.check_history ? admission.replay_pin->policy()->history : std::nullopt});
        if (request->surface) {
            auto const* declared = &*admission.replay_pin->policy();
            if (declared->catalog && state->write()->bound_mount(*declared->catalog))
                request->surface->model_hint.emplace(declared->target.model);
            auto* target = &request->surface->policy;
            apply_policy(target, resolved);
        } else
            request->resolved_policy.emplace(resolved);
        auto semantic_prefix =
            input.semantic_checkpoint ? request->frozen_input : ir::FrozenInput{};
        auto opaque_prefix = input.opaque_checkpoint ? request->frozen_input : ir::FrozenInput{};
        const auto hot_checked =
            input.hot_compact ? std::optional(budget::PaidHotCompactCheck::ok) : std::nullopt;
        CompactProjection projection{
            semantic_prefix, opaque_prefix,
            semantic_prefix ? std::exchange(input.portable_handoff, {}) : std::nullopt,
            opaque_prefix ? std::exchange(input.opaque_successor, {}) : ir::FrozenInput{},
            semantic_prefix ? std::exchange(input.hot_compact, {}) : std::nullopt};
        measure_planned(
            state, std::exchange(input.budget, {}), input.retain_usage, input.retain_input,
            ff_static::bind_once(
                [state, hot_checked](auto call, auto admission, auto compact, auto done,
                                     budget::PreparedGeneration prepared) {
                    if (call.value && !state->write()->seal_generation_budget(call, &prepared)) {
                        done(HostCataloguePrepared{
                            transfer::move(admission),
                            {},
                            {0},
                            host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                         "native generation measurement seal refused")});
                        return;
                    }
                    if (compact && prepared.input) {
                        auto started = state->write()->begin_compact(
                            {*prepared.input, compact->pending, compact->tail,
                             std::exchange(compact->replay, {})});
                        if (std::holds_alternative<Failure>(started)) {
                            done(HostCataloguePrepared{transfer::move(admission),
                                                       {},
                                                       {0},
                                                       std::get<Failure>(transfer::move(started))});
                            return;
                        }
                        done(HostCataloguePrepared{transfer::move(admission),
                                                   transfer::move(prepared),
                                                   std::get<compact::AttemptId>(started)});
                        return;
                    }
                    done(HostCataloguePrepared{
                        transfer::move(admission), transfer::move(prepared), {0}, {}, hot_checked});
                },
                input.generation_call, transfer::move(admission), std::exchange(input.compact, {}),
                transfer::move(done)),
            transfer::move(projection));
    }

  public:
    HostCataloguePrepared prepare_catalogue_request(HostCataloguePreparation input) noexcept {
        return submit<HostCataloguePrepared>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                prepare_catalogue_on_lane(state, transfer::move(input), transfer::move(done));
            },
            {{HostCatalogCode::closed}}, {{HostCatalogCode::busy}});
    }

    PreparedCompact prepare_compact_generation(PrepareCompactGeneration input) noexcept {
        if (input.budget.limits.verify)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "compact source preparation cannot count");
        return submit<PreparedCompact>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                auto pending = input.pending;
                auto tail = input.tail;
                measure_planned(
                    state, std::exchange(input.budget, {}), false, true,
                    ff_static::bind_once(
                        [state, pending, tail](auto replay, auto done,
                                               budget::PreparedGeneration prepared) {
                            if (!prepared.input) {
                                done(PreparedCompact(
                                    PreparedCompactGeneration{transfer::move(prepared)}));
                                return;
                            }
                            auto started = state->write()->begin_compact(
                                {*prepared.input, pending, tail, transfer::move(replay)});
                            if (auto* failure = std::get_if<Failure>(&started)) {
                                done(PreparedCompact(std::get<Failure>(transfer::move(started))));
                                return;
                            }
                            done(PreparedCompact(PreparedCompactGeneration{
                                transfer::move(prepared), std::get<compact::AttemptId>(started)}));
                        },
                        std::exchange(input.replay, {}), transfer::move(done)),
                    {});
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }

  private:
    // Explicit materialized control input. The single decode owns the detached
    // request; the fixed view is a local semantic projection, not a new L pin.
    static budget::SwitchAssessmentReply
    assess_materialized_switch(StateAccess state, budget::PlanningInput input,
                               replay::PolicyPin pin, std::optional<std::string> source,
                               std::string target) {
        auto endpoint = input.request.key.endpoint;
        input.request.key.scope.assign("pal:control:model-switch:history");
        input.request.replay_policy.emplace<replay::GuardUse>(
            replay::GuardUse{pin, false, true, std::nullopt});
        auto measured =
            state->write()->measure_request(std::exchange(input.request, {}), false, {}, false);
        if (!measured.reply)
            return {measured.reply.code, measured.reply.diagnostic};
        if (!measured.right || measured.right->has_prefix())
            return {budget::Code::invalid, "materialized switch input has a native prefix"};
        auto limits =
            state->write()->bind_budget_limits(input.limits, measured.catalog, measured.right);
        if (std::holds_alternative<budget::Reply>(limits)) {
            auto refused = std::get<budget::Reply>(transfer::move(limits));
            return {refused.code, refused.diagnostic};
        }
        bool handoff = false, incompatible = false;
        std::vector<ir::Message> fixed_messages;
        auto const* messages = measured.right->messages.get();
        for (auto it = messages->cbegin(); it != messages->cend(); ++it) {
            auto const* message = &*it;
            if (message->prompt_region == ir::Region::settled_history)
                handoff |=
                    (message->replay && message->replay->payload.contains("_pal_compaction")) ||
                    (message->semantic_kind != "conversation_continuity" &&
                     message->semantic_kind != "runtime_context_summary");
            else
                fixed_messages.push_back(*message);
            incompatible |= !message->replay &&
                            replay::has_opaque(ir::MessageView(lease::access::make_ro(*message)));
        }
        auto sealed = ir::NativeValues::seal_messages(transfer::move(fixed_messages));
        if (std::holds_alternative<ir::Error>(sealed)) {
            auto refused = budget::reply_error(std::get<ir::Error>(transfer::move(sealed)));
            return {refused.code, refused.diagnostic, budget::SwitchStage::fixed};
        }
        auto fixed_request = measured.right->projected(
            std::get<ir::MessageBatch>(transfer::move(sealed)), measured.right->left,
            measured.right->frozen_input, measured.right->active_input);
        auto fixed = ir::NativeValues::seal_request(transfer::move(fixed_request));
        if (std::holds_alternative<ir::Error>(fixed)) {
            auto refused = budget::reply_error(std::get<ir::Error>(transfer::move(fixed)));
            return {refused.code, refused.diagnostic, budget::SwitchStage::fixed};
        }
        auto request_view = [endpoint](replay::GuardUse guard) {
            budget::Input view;
            view.key.endpoint.assign(endpoint);
            view.boundary.emplace<std::string>();
            view.preamble.assign("[]");
            view.replay_policy.emplace<replay::GuardUse>(transfer::move(guard));
            return view;
        };
        auto plan =
            budget::local_plan(measured.reply, std::get<budget::Limits>(transfer::move(limits)));
        if (!plan.measured)
            return {plan.measured.code, plan.measured.diagnostic};
        if (!plan.policy.admission || plan.policy.terms)
            return {budget::Code::invalid,
                    "native materialized switch budget omitted local verdict"};
        auto advice = *plan.policy.admission;
        return state->write()->measure_switch_advice(
            {request_view({pin, true, false, pin.policy()->history}),
             request_view({pin, false, false, pin.policy()->history}),
             {source.value_or(""), transfer::move(target), bool(source), handoff, incompatible,
              advice.compact_required, plan.policy.target, 0, advice.basis.reserved_output}},
            transfer::move(measured).right, std::get<ir::RequestRef>(transfer::move(fixed)));
    }
    template <class Done>
    static void measure_planned(StateAccess state, budget::PlanningInput input, bool retain_usage,
                                bool retain_input, Done done, CompactProjection projection) {
        auto measured = state->write()->measure_request(std::exchange(input.request, {}),
                                                        retain_usage, {}, retain_input);
        auto bound =
            measured.reply
                ? state->write()->bind_budget_limits(input.limits, measured.catalog, measured.right)
                : ModelHostState::BoundBudgetLimits(input.limits);
        if (auto* refused = std::get_if<budget::Reply>(&bound)) {
            done(budget::PreparedGeneration(refused->code, refused->diagnostic));
            return;
        }
        auto limits = std::get<budget::Limits>(bound);
        auto plan = budget::local_plan(measured.reply, limits);
        std::optional<budget::GenerateSeed> generation;
        if (retain_input && plan.measured)
            generation.emplace(
                budget::GenerateSeed{measured.endpoint,
                                     measured.right,
                                     {limits.standard},
                                     {limits.window, limits.max_input, limits.standard,
                                      plan.measured.estimate, plan.policy.target},
                                     measured.active_input,
                                     measured.recovery && !projection.semantic
                                         ? std::optional<budget::RecoverySeed>(
                                               budget::RecoverySeed{measured.recovery, limits})
                                         : std::nullopt,
                                     measured.catalog,
                                     std::exchange(projection.semantic, {}),
                                     std::exchange(projection.opaque, {}),
                                     std::exchange(projection.handoff, {}),
                                     std::exchange(projection.successor, {}),
                                     transfer::move(projection).hot});
        std::optional<budget::CountSeed> seed;
        if (plan.policy.terms)
            seed.emplace(budget::CountSeed{
                std::exchange(measured.endpoint, {}), std::exchange(measured.right, {}),
                *plan.policy.terms, measured.active_input, std::exchange(measured.catalog, {}),
                measured.recovery ? measured.recovery->generation_call : 0});
        done(budget::PreparedGeneration{
            {{transfer::move(plan), transfer::move(seed)}, transfer::move(measured).usage},
            transfer::move(generation)});
    }
    budget::PreparedGeneration plan_request(budget::PlanningInput input, bool retain_usage,
                                            bool retain_input) noexcept {
        return submit<budget::PreparedGeneration>(
            transfer::move(input),
            [retain_usage, retain_input](StateAccess state, auto input, auto done) {
                measure_planned(state, transfer::move(input), retain_usage, retain_input,
                                transfer::move(done), {});
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }

  public:
    budget::Planned plan_budget(budget::PlanningInput input) noexcept {
        return submit<budget::Planned>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                budget::plan_budget(
                    state->write()->measure_budget(std::exchange(input.request, {})), input.limits,
                    transfer::move(done));
            },
            {{budget::Code::closed, "native model host closed"}, {}},
            {{budget::Code::capacity, "native model host queue full"}, {}});
    }
    budget::Reply remember_budget(budget::Remember value) noexcept {
        return submit<budget::Reply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->remember_budget(transfer::move(value)));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    budget::Reply remember_usage(budget::RememberUsage value) noexcept {
        return submit<budget::Reply>(transfer::move(value),
                                     [](StateAccess state, auto value, auto done) {
                                         done(
                                             state->write()->remember_usage(transfer::move(value)));
                                     },
                                     {budget::Code::closed, "native model host closed"},
                                     {budget::Code::capacity, "native model host queue full"});
    }
    LeftReceipt forget_left(LeftAccess value) noexcept {
        return submit<LeftReceipt>(transfer::move(value),
                                   [](StateAccess state, auto value, auto done) {
                                       done(state->write()->forget_left(transfer::move(value)));
                                   },
                                   {LeftCode::stale, "native model host closed"},
                                   {LeftCode::capacity, "native model host queue full"});
    }
    MountReply mount(MountInput value) noexcept {
        return mount_config(MountRequest(transfer::move(value)));
    }
    MountReply mount_config(MountRequest value) noexcept {
        return submit<MountReply>(transfer::move(value),
                                  [](StateAccess state, auto value, auto done) {
                                      done(state->write()->mount(transfer::move(value), {}));
                                  },
                                  {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    CloseResult configure_secrets(security::SecretStoreSetup input) noexcept {
        return submit<CloseResult>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                done(state->write()->configure_secrets(transfer::move(input)));
            },
            CloseResult(host_failure(FailureKind::closed, Extent::not_submitted)),
            CloseResult(host_failure(FailureKind::unavailable, Extent::not_submitted)));
    }
    RegistryStatus retire(std::string endpoint) noexcept {
        return submit<RegistryStatus>(transfer::move(endpoint),
                                      [](StateAccess state, auto endpoint, auto done) {
                                          done(state->write()->retire(transfer::move(endpoint)));
                                      },
                                      {RegistryCode::closed}, {RegistryCode::capacity});
    }
    RegistryStatus retain(EndpointIds endpoints) noexcept {
        return submit<RegistryStatus>(transfer::move(endpoints),
                                      [](StateAccess state, auto endpoints, auto done) {
                                          done(state->write()->retain(transfer::move(endpoints)));
                                      },
                                      {RegistryCode::closed}, {RegistryCode::capacity});
    }
    DelayOpened begin_delay(DelayMilliseconds value) noexcept {
        return wait<DelayOpened>(
            [value](StateAccess state, auto done) { done(state->write()->begin_delay(value)); },
            {{PollCode::unavailable}}, {{PollCode::overflow}}, false);
    }
    DelayTaken take_delay(HostNumber id) noexcept {
        return wait<DelayTaken>(
            [id](StateAccess state, auto done) { done(state->write()->take_delay(id)); },
            {{PollCode::unavailable}}, {{PollCode::busy}}, false);
    }
    PollStatus cancel_delay(HostNumber id) noexcept {
        return wait<PollStatus>(
            [id](StateAccess state, auto done) { done(state->write()->cancel_delay(id)); },
            {PollCode::unavailable}, {PollCode::busy}, false);
    }
    usage::Reply apply_usage(usage::Command value) noexcept {
        return submit<usage::Reply>(transfer::move(value),
                                    [](StateAccess state, auto value, auto done) {
                                        done(state->write()->apply_usage(transfer::move(value)));
                                    },
                                    {usage::Code::unavailable}, {usage::Code::busy});
    }
    endpoints::Inventory read_endpoint_catalog(endpoints::Query value) noexcept {
        return wait<endpoints::Inventory>(
            [value](StateAccess state, auto done) {
                done(state->write()->read_endpoint_catalog(value));
            },
            {settings::Code::unavailable, 0, "native model owner closed"},
            {settings::Code::busy, 0, "native model owner queue full"}, false);
    }
    endpoints::DeclarationInventory read_endpoint_declarations(endpoints::Query value) noexcept {
        return wait<endpoints::DeclarationInventory>(
            [value](StateAccess state, auto done) {
                done(state->write()->read_endpoint_declarations(value));
            },
            {settings::Code::unavailable, 0, "native model host closed"},
            {settings::Code::busy, 0, "native model host queue full"}, false);
    }
    HostEndpointPolicyInventory read_endpoint_policies(HostEndpointPolicyQuery value) noexcept {
        return submit<HostEndpointPolicyInventory>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_endpoint_policies(transfer::move(value)));
            },
            {HostEndpointPolicyCode::closed}, {HostEndpointPolicyCode::busy});
    }
    endpoints::RevisionInventory
    read_endpoint_catalog_revision(endpoints::RevisionQuery value) noexcept {
        return submit<endpoints::RevisionInventory>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_endpoint_catalog_revision(transfer::move(value)));
            },
            {settings::Code::unavailable, 0, "native model owner closed"},
            {settings::Code::busy, 0, "native model owner queue full"});
    }
    settings::EffortBatchResolution
    resolve_configured_effort_batch(settings::EffortBatchQuery value) noexcept {
        return submit<settings::EffortBatchResolution>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->resolve_configured_effort_batch(transfer::move(value)));
            },
            {{settings::Code::unavailable}, {}}, {{settings::Code::busy}, {}});
    }
    settings::EffortResolution resolve_configured_effort(settings::EffortQuery value) noexcept {
        return submit<settings::EffortResolution>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->resolve_configured_effort(transfer::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    HostCatalogueBindingReceipt read_catalogue_binding(HostCatalogueRouteQuery value) noexcept {
        return submit<HostCatalogueBindingReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_catalogue_binding(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueRouteReceipt select_catalogue_route(HostCatalogueRouteQuery value) noexcept {
        return submit<HostCatalogueRouteReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->select_catalogue_route(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueViewReceipt read_catalogue_view(HostCatalogueViewQuery value) noexcept {
        return wait<HostCatalogueViewReceipt>(
            [value](StateAccess state, auto done) {
                done(state->write()->read_catalogue_view(value));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy}, false);
    }
    HostCatalogueReminderReceipt
    read_catalogue_reminder(HostCatalogueReminderQuery value) noexcept {
        return wait<HostCatalogueReminderReceipt>(
            [value](StateAccess state, auto done) {
                done(state->write()->read_catalogue_reminder(value));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy}, false);
    }
    HostCatalogueCacheReceipt read_catalogue_cache_snapshot(HostCatalogueViewQuery value) noexcept {
        return wait<HostCatalogueCacheReceipt>(
            [value](StateAccess state, auto done) {
                done(state->write()->read_catalogue_cache_snapshot(value));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy}, false);
    }
    HostCatalogueMetadataReceipt read_catalogue_metadata(HostCatalogueRouteQuery value) noexcept {
        return submit<HostCatalogueMetadataReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_catalogue_metadata(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    GenerationCallReceipt generation_call(GenerationCallCommand value) noexcept {
        return submit<GenerationCallReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->generation_call(transfer::move(value)));
            },
            {GenerationCallCode::closed}, {GenerationCallCode::capacity});
    }
    HostCatalogueSettingsReceipt
    capture_catalogue_settings(HostCatalogueSettingsQuery value) noexcept {
        return submit<HostCatalogueSettingsReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->capture_catalogue_settings(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueOutputReceipt read_catalogue_output(HostCatalogueOutputQuery value) noexcept {
        return submit<HostCatalogueOutputReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_catalogue_output(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueEffortReadReceipt read_catalogue_effort(HostCatalogueEffortRead value) noexcept {
        return submit<HostCatalogueEffortReadReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->read_catalogue_effort(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueEffortReceipt write_catalogue_effort(HostCatalogueEffortCommit value) noexcept {
        return submit<HostCatalogueEffortReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->write_catalogue_effort(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogReplayReceipt catalog_replay_policy(HostCatalogReplayQuery value) noexcept {
        return submit<HostCatalogReplayReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->catalog_replay_policy(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostGenerationPolicyReceipt compile_catalog_policy(HostGenerationPolicyQuery value) noexcept {
        return submit<HostGenerationPolicyReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->compile_catalog_policy(transfer::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogReceipt configure_catalog(HostCatalogUpdate value) noexcept {
        return submit<HostCatalogReceipt>(transfer::move(value),
                                          [](StateAccess state, auto value, auto done) {
                                              state->write()->configure_catalog(
                                                  transfer::move(value), transfer::move(done));
                                          },
                                          {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostPersistedCatalogueReceipt
    configure_persisted_catalogue(HostPersistedCatalogueQuery value) noexcept {
        return submit<HostPersistedCatalogueReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                state->write()->configure_persisted_catalogue(transfer::move(value),
                                                              transfer::move(done));
            },
            HostPersistedCatalogueReceipt(HostCatalogReceipt{HostCatalogCode::closed}),
            HostPersistedCatalogueReceipt(HostCatalogReceipt{HostCatalogCode::busy}));
    }
    HostSelectionReceipt prepare_selection(HostSelectionPrepare value) noexcept {
        return submit<HostSelectionReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                state->write()->prepare_selection(transfer::move(value), transfer::move(done), {});
            },
            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    HostSelectionReceipt commit_selection(HostSelectionCommit value) noexcept {
        return submit<HostSelectionReceipt>(transfer::move(value),
                                            [](StateAccess state, auto value, auto done) {
                                                state->write()->commit_selection(
                                                    transfer::move(value), transfer::move(done));
                                            },
                                            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    HostSelectionReceipt finish_selection(HostSelectionFinish value) noexcept {
        return submit<HostSelectionReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->finish_selection(transfer::move(value)));
            },
            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    settings::SelectionReceipt selection_settings(settings::SelectionCommand value) noexcept {
        return submit<settings::SelectionReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->selection_settings(transfer::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    settings::Reply apply_settings(settings::Command value) noexcept {
        return submit<settings::Reply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->apply_settings(transfer::move(value)));
            },
            {settings::Code::unavailable}, {settings::Code::busy});
    }
    ::pal::native_v1::model::cache_configuration::Receipt
    cache_configuration(::pal::native_v1::model::cache_configuration::Command value) noexcept {
        using Receipt = ::pal::native_v1::model::cache_configuration::Receipt;
        return submit<Receipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->configure_cache(transfer::move(value)));
            },
            Receipt{{settings::Code::unavailable}}, Receipt{{settings::Code::busy}});
    }
    settings::SnapshotReceipt snapshot_settings(settings::SnapshotCommand value) noexcept {
        return submit<settings::SnapshotReceipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->snapshot_settings(transfer::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    HostTypedBindingPolicyReply typed_binding_policy(HostBindingPolicyQuery value) noexcept {
        return submit<HostTypedBindingPolicyReply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->typed_binding_policy(transfer::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    HostBindingPolicyReply binding_policy(HostBindingPolicyQuery value) noexcept {
        return submit<HostBindingPolicyReply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->binding_policy(transfer::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    HostCacheLifetimeReply cache_lifetime(HostCacheLifetimeQuery value) noexcept {
        return submit<HostCacheLifetimeReply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->cache_lifetime(transfer::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    anchor::Reply cache_anchor(anchor::Query value) noexcept {
        return submit<anchor::Reply>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->cache_anchor(transfer::move(value)));
            },
            host_failure(FailureKind::closed, Extent::not_submitted),
            host_failure(FailureKind::unavailable, Extent::not_submitted));
    }
    reminder::Receipt cache_reminder(reminder::Command value) noexcept {
        return submit<reminder::Receipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->cache_reminder(transfer::move(value)));
            },
            {reminder::Code::closed}, {reminder::Code::capacity});
    }
    keepalive::Receipt keepalive_account(keepalive::Command value) noexcept {
        return submit<keepalive::Receipt>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->keepalive_account(transfer::move(value)));
            },
            {keepalive::Code::closed}, {keepalive::Code::capacity});
    }
    RegistryJoin shutdown() noexcept {
        if (native_operations_used_.sent() && !on_consumer())
            return {{RegistryCode::wrong_owner}};
        auto joined = wait<RegistryJoin>(
            [](StateAccess state, auto done) { done(state->write()->shutdown()); },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}}, false);
        if (joined && on_consumer())
            for (auto channel = native_operations_.cbegin(); channel != native_operations_.cend();
                 ++channel)
                if (*channel && (*channel)->pending_receipt())
                    return {{RegistryCode::bound_with_work}};
        return joined;
    }
#define HOST_OPERATION(Name, Argument, Result, FailureExtent)                                      \
    Result Name(Argument value) noexcept {                                                         \
        return submit<Result>(                                                                     \
            transfer::move(value),                                                                 \
            [](StateAccess state, auto value, auto done) {                                         \
                state->write()->Name(transfer::move(value), transfer::move(done));                 \
            },                                                                                     \
            Result(host_failure(FailureKind::closed, Extent::FailureExtent)),                      \
            Result(host_failure(FailureKind::unavailable, Extent::FailureExtent)));                \
    }
    template <class Result, class Input, class Function>
    Result open_stream(Input value, Function function) noexcept {
        PollIndex staged;
        int poll_fd = -1;
        if (value.poll) {
            if (!on_consumer())
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll wrong owner");
            collect_retired_polls();
            if (polls_.borrow_ro()->values.size() >= capacity_)
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll capacity");
            auto channel = storage::try_owner<AsyncObservation>();
            if (!channel)
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll allocation");
            auto poll_opened = channel->opened();
            if (!poll_opened.status)
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll descriptor initialization: " +
                                        std::to_string(poll_opened.status.system));
            poll_fd = poll_opened.fd;
            staged.emplace(0, transfer::move(channel));
        }
        auto result = submit<Result>(
            transfer::move(value),
            ff_static::bind_once(
                [](auto function, StateAccess state, auto value, auto done) {
                    if constexpr (requires {
                                      value.catalog;
                                      value.input.endpoint;
                                  }) {
                        if (!state->write()->catalog_current(value.catalog, value.input.endpoint)) {
                            done(Result(
                                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                             "stale retained endpoint catalogue generation")));
                            return;
                        }
                    }
                    function(state, transfer::move(value), transfer::move(done));
                },
                transfer::move(function)),
            Result(host_failure(FailureKind::closed)),
            Result(host_failure(FailureKind::unavailable)));
        if (!staged.empty()) {
            if (auto* opened = std::get_if<HostOpened>(&result)) {
                opened->poll_fd = poll_fd;
                auto number = opened->id.value;
                auto node = staged.extract(0);
                node.key() = number;
                polls_->insert(transfer::move(node));
            }
        }
        return result;
    }
    HostGenerationSettlement finish_catalogue_generation(HostRecoveryProgramStart value) noexcept {
        return submit<HostGenerationSettlement>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->finish_catalogue_generation(transfer::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostRecoveryProgramStarted start_recovery_program(HostRecoveryProgramStart value) noexcept {
        return submit<HostRecoveryProgramStarted>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->start_recovery_program(transfer::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostRecoveryProgramStarted abort_recovery_program(HostNumber value) noexcept {
        return wait<HostRecoveryProgramStarted>(
            [value](StateAccess state, auto done) {
                done(state->write()->abort_recovery_program(value));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable), true);
    }
    HostRecoveryProgramResult advance_recovery_program(HostRecoveryProgramAdvance value) noexcept {
        return open_stream<HostRecoveryProgramResult>(
            transfer::move(value),
            [](StateAccess state, HostRecoveryProgramAdvance input, auto done) {
                state->write()->advance_recovery_program(transfer::move(input),
                                                         transfer::move(done));
            });
    }
    HostRecoveryBudgetOpening prepare_recovery_budget(HostRecoveryBudgetProbe value) noexcept {
        return open_stream<HostRecoveryBudgetOpening>(
            transfer::move(value), [](StateAccess state, HostRecoveryBudgetProbe input, auto done) {
                state->write()->prepare_recovery_budget(transfer::move(input),
                                                        transfer::move(done));
            });
    }
    recovery::BudgetResult finish_recovery_budget(HostRecoveryBudgetFinish value) noexcept {
        return submit<recovery::BudgetResult>(
            transfer::move(value),
            [](StateAccess state, auto value, auto done) {
                done(state->write()->finish_recovery_budget(transfer::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostGenerateResult generate_recovery(HostRecoveryGenerate value) noexcept {
        return open_stream<HostGenerateResult>(
            transfer::move(value), [](StateAccess state, HostRecoveryGenerate input, auto done) {
                state->write()->generate_recovery(transfer::move(input), transfer::move(done));
            });
    }
    HostGenerateResult generate(HostGenerate value) noexcept {
        return open_stream<HostGenerateResult>(
            transfer::move(value), [](StateAccess state, HostGenerate input, auto done) {
                state->write()->generate(transfer::move(input), transfer::move(done), {}, {}, {},
                                         {});
            });
    }
    HostGenerateResult prepare_keepalive(HostKeepaliveOpen value) noexcept {
        return open_stream<HostGenerateResult>(
            transfer::move(value), [](StateAccess state, HostKeepaliveOpen input, auto done) {
                state->write()->prepare_keepalive(transfer::move(input), transfer::move(done));
            });
    }

  private:
    enum class OpeningCheck { ok, binding, prefix };
    static Failure refused_opening(OpeningCheck code) noexcept {
        return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                            code == OpeningCheck::binding ? "retained request binding mismatch"
                                                          : "invalid retained request prefix");
    }
    template <class Input>
    static OpeningCheck bind_measured_opening(GenerateOpening* opening, Input* input) noexcept {
        if (!opening->seed.right || opening->seed.endpoint != opening->mount.endpoint() ||
            !opening->timeout_ms)
            return OpeningCheck::binding;
        if (!valid_measured_prefix(&opening->projection, bool(opening->left),
                                   opening->seed.active_input))
            return OpeningCheck::prefix;
        input->input.endpoint.assign(std::exchange(opening->seed.endpoint, {}));
        input->input.timeout_ms = opening->timeout_ms;
        input->mount.emplace(std::exchange(opening->mount, {}));
        input->poll = opening->poll;
        if (opening->left)
            input->left.emplace(*std::exchange(opening->left, std::nullopt));
        if (opening->seed.catalog)
            input->catalog.emplace(*std::exchange(opening->seed.catalog, std::nullopt));
        return OpeningCheck::ok;
    }
    template <class Result, class Input, class Start, class Done>
    static void project_measured_on_lane(StateAccess state, ir::RequestRef right,
                                         CountProjection projection, Input args, Start start,
                                         Done done) {
        auto wire = project_measured_input(transfer::move(right), transfer::move(projection));
        if (std::holds_alternative<Failure>(wire)) {
            done(Result(std::get<Failure>(transfer::move(wire))));
            return;
        }
        start(state, transfer::move(args), transfer::move(done),
              std::get<ir::RequestRef>(transfer::move(wire)));
    }
    template <class Result, class Input, class Start>
    Result open_measured(GenerateOpening opening, Input input, Start start) noexcept {
        if (auto code = bind_measured_opening(&opening, &input); code != OpeningCheck::ok)
            return refused_opening(code);
        return open_stream<Result>(
            transfer::move(input),
            ff_static::bind_once(
                [start](auto right, auto projection, StateAccess state, Input args, auto done) {
                    project_measured_on_lane<Result>(
                        state, transfer::move(right), transfer::move(projection),
                        transfer::move(args), start, transfer::move(done));
                },
                std::exchange(opening.seed.right, {}), std::exchange(opening.projection, {})));
    }
    static std::pair<GenerateOpening, HostGenerate>
    split_retained_generate(RetainedGenerate value) noexcept {
        HostGenerate input{{},
                           std::exchange(value.response_id, {}),
                           value.stream,
                           {},
                           {},
                           false,
                           {},
                           std::exchange(value.cache_scope, {}),
                           std::exchange(value.context, {}),
                           value.retry,
                           std::exchange(value.recovery, {}),
                           value.opening.seed.recovery};
        return {transfer::move(value).opening, transfer::move(input)};
    }
    static constexpr auto start_retained_generation = [](StateAccess state, HostGenerate input,
                                                         auto done, ir::RequestRef right) {
        state->write()->generate_retained_with_call(transfer::move(input), transfer::move(done),
                                                    transfer::move(right), {}, {}, {});
    };
    template <class Done>
    static void generate_retained_on_lane(StateAccess state, RetainedGenerate value, Done done,
                                          GenerationAccounting accounting, bool prompt_debug,
                                          std::string human_turn) {
        if (value.opening.seed.hot_compact &&
            (accounting != GenerationAccounting::human ||
             value.context.purpose != GenerationPurpose::semantic_compaction ||
             !value.opening.seed.semantic_prefix)) {
            done(HostGenerateResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "native paid compact requires bound semantic accounting")));
            return;
        }
        if (value.opening.seed.opaque_prefix || value.opening.seed.opaque_successor) {
            done(HostGenerateResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "opaque compact seed is not generation authority")));
            return;
        }
        if (value.response_id.empty()) {
            done(HostGenerateResult(host_failure(
                FailureKind::invalid_request, Extent::not_submitted, "missing response identity")));
            return;
        }
        auto parts = split_retained_generate(transfer::move(value));
        auto opening = std::exchange(parts.first, {});
        auto input = transfer::move(parts).second;
        input.accounting = accounting;
        auto reminder_estimate =
            accounting == GenerationAccounting::human
                ? std::optional<std::uint64_t>(opening.seed.compact_facts.estimate)
                : std::nullopt;
        if (auto code = bind_measured_opening(&opening, &input); code != OpeningCheck::ok) {
            done(HostGenerateResult(refused_opening(code)));
            return;
        }
        if (!state->write()->catalog_current(input.catalog, input.input.endpoint)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "stale retained endpoint catalogue generation")));
            return;
        }
        project_measured_on_lane<HostGenerateResult>(
            state, std::exchange(opening.seed.right, {}), std::exchange(opening.projection, {}),
            transfer::move(input),
            ff_static::bind_once(
                [prompt_debug, reminder_estimate](auto human_turn, auto hot, StateAccess state,
                                                  HostGenerate request, auto complete,
                                                  ir::RequestRef right) {
                    auto error = prompt_debug ? human_debug::request(right, request.response_id)
                                              : PromptDebugCode::not_requested;
                    state->write()->generate_retained_with_call(
                        transfer::move(request),
                        ff_static::bind_once(
                            [error](auto complete, HostGenerateResult result) {
                                if (auto* opened = std::get_if<HostOpened>(&result))
                                    opened->debug_failure = error;
                                complete(transfer::move(result));
                            },
                            transfer::move(complete)),
                        transfer::move(right), reminder_estimate, transfer::move(human_turn),
                        transfer::move(hot));
                },
                transfer::move(human_turn), std::exchange(opening.seed.hot_compact, {})),
            transfer::move(done));
    }

    template <class Done>
    static void generate_human_on_lane(StateAccess state, BoundHumanGenerate value, Done done) {
        auto const* seed = &value.input.opening.seed;
        const bool conversation_tools = value.kind == HumanGenerateKind::ordinary ||
                                        value.kind == HumanGenerateKind::side_question ||
                                        value.kind == HumanGenerateKind::semantic_compact;
        const bool valid_tools = valid_human_tools(seed->right, conversation_tools);
        if (!seed->catalog ||
            bool(seed->semantic_prefix) != (value.kind == HumanGenerateKind::semantic_compact) ||
            seed->opaque_prefix || seed->opaque_successor ||
            (seed->semantic_handoff && !seed->semantic_prefix) || !seed->right || !valid_tools) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid human accounting route")));
            return;
        }
        auto purpose = GenerationPurpose::conversation;
        if (value.kind == HumanGenerateKind::side_question) {
            if (seed->right->logical_scope_id.empty() ||
                seed->right->logical_scope_id == "pal:resident") {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "side-question scope is not isolated")));
                return;
            }
            purpose = GenerationPurpose::side_question;
        } else if (value.kind == HumanGenerateKind::isolated_text) {
            if (seed->right->logical_scope_id.empty() ||
                seed->right->logical_scope_id == "pal:resident" || value.prompt_debug ||
                value.input.stream || value.input.opening.poll || seed->hot_compact ||
                seed->semantic_handoff) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "invalid isolated text generation")));
                return;
            }
            purpose = GenerationPurpose::isolated_text;
        } else if (value.kind == HumanGenerateKind::tool_transform) {
            if (!seed->right->logical_scope_id.starts_with("transform:") || value.prompt_debug ||
                value.input.stream || value.input.opening.poll) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "invalid isolated tool transform")));
                return;
            }
            purpose = GenerationPurpose::tool_transform;
        } else if (value.kind == HumanGenerateKind::semantic_compact)
            purpose = GenerationPurpose::semantic_compaction;
        else if (value.kind != HumanGenerateKind::ordinary) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid human generation purpose")));
            return;
        }
        if (value.kind != HumanGenerateKind::ordinary &&
            (!value.cache_turn.empty() || !value.sealed_round_through.empty())) {
            done(HostGenerateResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "isolated human generation cannot capture an ordinary cache")));
            return;
        }
        generate_bound_on_lane(state, std::exchange(value.input, {}), transfer::move(done),
                               GenerationAccounting::human, purpose, value.prompt_debug,
                               std::exchange(value.cache_turn, {}),
                               std::exchange(value.sealed_round_through, {}));
    }
    template <class Done>
    static void generate_bound_on_lane(StateAccess state, BoundRetainedGenerate value, Done done,
                                       GenerationAccounting accounting, GenerationPurpose purpose,
                                       bool prompt_debug, std::string human_turn,
                                       std::string sealed_round_through) {
        auto* opening = &value.opening;
        if (opening->seed.hot_compact &&
            (accounting != GenerationAccounting::human ||
             purpose != GenerationPurpose::semantic_compaction || !opening->seed.semantic_prefix ||
             !opening->seed.catalog || opening->seed.semantic_handoff || value.stream ||
             opening->poll ||
             state->write()->check_hot_compact(*opening->seed.hot_compact,
                                               *opening->seed.catalog) !=
                 budget::PaidHotCompactCheck::ok)) {
            done(HostGenerateResult(
                host_failure(FailureKind::closed, Extent::not_submitted,
                             "native paid compact measured deadline unavailable")));
            return;
        }
        if (opening->seed.opaque_prefix || opening->seed.opaque_successor ||
            (opening->seed.semantic_handoff && !opening->seed.semantic_prefix)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid compact seed generation authority")));
            return;
        }
        if (!opening->seed.catalog || opening->seed.catalog->endpoint != opening->seed.endpoint) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "missing committed endpoint binding")));
            return;
        }
        if (opening->seed.semantic_prefix) {
            auto route = state->write()->compact_route(*opening->seed.catalog);
            auto selected = state->write()->select_catalogue_route(
                {opening->seed.catalog->generation, {}, false});
            auto handoff = opening->seed.semantic_handoff &&
                           state->write()->valid_handoff(&*opening->seed.catalog,
                                                         &*opening->seed.semantic_handoff);
            if (!route ||
                (route->mode != HostCompactMode::semantic_checkpoint && !handoff &&
                 !opening->seed.hot_compact) ||
                (opening->seed.semantic_handoff && !handoff) ||
                selected.code != HostCatalogCode::ok ||
                selected.endpoint != std::optional<std::string>(opening->seed.endpoint) ||
                opening->projection.detached != opening->seed.semantic_prefix ||
                !opening->seed.right ||
                !valid_compact_tools(&opening->seed.right->tools,
                                     opening->seed.right->policy.tool_choice)) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "semantic compact binding changed")));
                return;
            }
        }
        auto mount = state->write()->bound_mount(*opening->seed.catalog);
        if (!mount) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "committed endpoint binding unavailable")));
            return;
        }
        generate_retained_on_lane(state,
                                  {{std::exchange(opening->seed, {}),
                                    std::exchange(opening->projection, {}),
                                    MountRequest(*transfer::move(mount)),
                                    {},
                                    opening->timeout_ms,
                                    opening->poll},
                                   std::exchange(value.response_id, {}),
                                   value.stream,
                                   {},
                                   {purpose, {}, transfer::move(sealed_round_through)}},
                                  transfer::move(done), accounting, prompt_debug,
                                  transfer::move(human_turn));
    }

  public:
    HostGenerateResult generate_retained(RetainedGenerate value) noexcept {
        if (value.opening.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native paid compact requires bound semantic accounting");
        if (value.opening.seed.opaque_prefix || value.opening.seed.opaque_successor)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "opaque compact seed is not generation authority");
        if (value.response_id.empty())
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "missing response identity");
        auto parts = split_retained_generate(transfer::move(value));
        auto opening = std::exchange(parts.first, {});
        auto input = transfer::move(parts).second;
        return open_measured<HostGenerateResult>(transfer::move(opening), transfer::move(input),
                                                 start_retained_generation);
    }
    HostAuxResult prepare_retained_aux(RetainedAux value) noexcept {
        if (value.opening.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter auxiliary route");
        if (value.kind == AuxKind::describe_compact)
            value.opening.poll = false;
        return open_measured<HostAuxResult>(
            std::exchange(value.opening, {}),
            HostAux{{}, value.kind, value.mode, value.target, {}, false, {}},
            [](StateAccess state, HostAux input, auto done, ir::RequestRef right) {
                state->write()->prepare_aux(transfer::move(input), transfer::move(done), {},
                                            transfer::move(right), {}, {}, {});
            });
    }
    HostAuxResult prepare_aux(HostAux value) noexcept {
        if (value.kind == AuxKind::describe_compact)
            value.poll = false;
        return open_stream<HostAuxResult>(
            transfer::move(value), [](StateAccess state, HostAux input, auto done) {
                state->write()->prepare_aux(transfer::move(input), transfer::move(done), {}, {}, {},
                                            {}, {});
            });
    }
    HostBudgetOpening prepare_budget_count(HostBudgetCount input) noexcept {
        auto* request = &input.request;
        if (request->kind != AuxKind::count || request->mode != CountMode::generation ||
            request->target)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "budget count requires generation input");
        auto terms = input.terms;
        return open_count(transfer::move(input).request, terms, {}, {});
    }
    HostBudgetOpening open_retained_count(RetainedCount input) noexcept {
        auto terms = input.seed.terms;
        return open_measured_count(transfer::move(input), CountMode::generation, terms);
    }
    CompactStarted begin_compact(CompactStart input) noexcept {
        if (input.seed.opaque_prefix || input.seed.opaque_successor)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native opaque attempt requires catalogue preparation");
        return submit<CompactStarted>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                done(state->write()->begin_compact(transfer::move(input)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    compact::Step control_compact(compact::Control input) noexcept {
        compact::Step refused{compact::Action::refused, 0, "native compact owner unavailable"};
        return wait<compact::Step>(
            [input](StateAccess state, auto done) {
                if (state->write()->compact_program_owned(input.attempt))
                    done(compact::Step{compact::Action::refused, 0, "compact program owns effect"});
                else
                    done(state->write()->control_compact(input));
            },
            refused, refused, false);
    }
    compact::CatalogueCompleted finalize_catalogue_compact(HostNumber input) noexcept {
        return wait<compact::CatalogueCompleted>(
            [input](StateAccess state, auto done) {
                if (state->write()->compact_program_owned({input.value}))
                    done(compact::CatalogueCompleted(
                        compact::Step{compact::Action::refused, 0,
                                      "Compact admission received an out-of-order receipt"}));
                else
                    done(state->write()->finalize_catalogue_compact(input));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable), false);
    }
    compact::ReplayCompleted complete_compact_replay(compact::CompleteReplay input) noexcept {
        return wait<compact::ReplayCompleted>(
            [input](StateAccess state, auto done) {
                if (state->write()->compact_program_owned(input.attempt))
                    done(compact::ReplayCompleted(compact::Step{
                        compact::Action::refused, 0, "compact program owns completion"}));
                else
                    done(state->write()->complete_compact_replay(input));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable), false);
    }
    compact::FailureDisposition finish_compact(compact::Finish input) noexcept {
        return wait<compact::FailureDisposition>(
            [input](StateAccess state, auto done) { done(state->write()->finish_compact(input)); },
            compact::FailureDisposition::invalid, compact::FailureDisposition::invalid, false);
    }
    CompactProgramResult advance_compact_program(CompactProgramAdvance input) noexcept {
        return open_stream<CompactProgramResult>(
            transfer::move(input), [](StateAccess state, CompactProgramAdvance args, auto done) {
                state->write()->advance_compact_program(transfer::move(args), transfer::move(done),
                                                        false, false, {});
            });
    }
    HostAuxResult describe_owned_compact_pair(OwnedCompactPair input) noexcept {
        return submit<HostAuxResult>(
            transfer::move(input),
            [](StateAccess state, auto input, auto done) {
                if (state->write()->compact_program_owned(input.attempt))
                    done(HostAuxResult(host_failure(FailureKind::invalid_request,
                                                    Extent::not_submitted,
                                                    "compact program owns descriptions")));
                else
                    state->write()->describe_owned_compact_pair(transfer::move(input),
                                                                transfer::move(done));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostAuxResult open_owned_compact(OwnedCompactOpening input) noexcept {
        auto operation = input.operation;
        auto describe = operation != compact::OwnedOp::submit;
        auto seed = input.opening.seed;
        if (describe)
            input.opening.poll = false;
        return open_measured<HostAuxResult>(
            std::exchange(input.opening, {}),
            HostAux{{},
                    describe ? AuxKind::describe_compact : AuxKind::compact,
                    CountMode::generation,
                    0,
                    {},
                    false,
                    {}},
            ff_static::bind_once(
                [attempt = input.attempt, operation](auto seed, StateAccess state, HostAux args,
                                                     auto done, ir::RequestRef right) {
                    if (state->write()->compact_program_owned(attempt))
                        done(HostAuxResult(host_failure(FailureKind::invalid_request,
                                                        Extent::not_submitted,
                                                        "compact program owns submission")));
                    else
                        state->write()->prepare_owned_compact(
                            transfer::move(args), attempt, operation, transfer::move(seed),
                            transfer::move(right), transfer::move(done), {}, {});
                },
                transfer::move(seed)));
    }
    HostBudgetOpening open_compact_count(CompactCountOpening input) noexcept {
        auto stage = input.stage;
        auto opening = std::exchange(input.opening, {});
        if (!opening.seed.right || opening.seed.endpoint != opening.mount.endpoint() ||
            !opening.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "retained request binding mismatch");
        if (!valid_measured_prefix(&opening.projection, bool(opening.left),
                                   opening.seed.active_input))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid retained request prefix");
        auto mode = stage == compact::CountStage::source ? CountMode::compact_source
                                                         : CountMode::generation;
        auto facts = opening.seed.compact_facts;
        bool poll = opening.poll && (stage != compact::CountStage::pending ||
                                     compact::needs_pending_count(facts.estimate, facts.target));
        HostAux args{{opening.seed.endpoint, {}, opening.timeout_ms},
                     AuxKind::count,
                     mode,
                     0,
                     std::exchange(opening.mount, {}),
                     poll,
                     std::exchange(opening.left, {}),
                     opening.seed.catalog};
        return open_stream<HostBudgetOpening>(
            transfer::move(args),
            ff_static::bind_once(
                [attempt = input.attempt, stage](auto seed, auto projection, StateAccess state,
                                                 HostAux args, auto done) {
                    if (state->write()->compact_program_owned(attempt))
                        done(HostBudgetOpening(host_failure(FailureKind::invalid_request,
                                                            Extent::not_submitted,
                                                            "compact program owns count")));
                    else
                        state->write()->prepare_compact_count(
                            transfer::move(args), attempt, stage, transfer::move(seed),
                            transfer::move(projection), transfer::move(done));
                },
                std::exchange(opening.seed, {}), std::exchange(opening.projection, {})));
    }
    OwnedSuccessorResult open_catalogue_successor(CatalogueSuccessorOpening input) noexcept {
        if (!input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native successor preparation");
        return open_stream<OwnedSuccessorResult>(
            transfer::move(input),
            [](StateAccess state, CatalogueSuccessorOpening args, auto done) {
                if (state->write()->compact_program_owned(args.attempt))
                    done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                           Extent::not_submitted,
                                                           "compact program owns successor")));
                else
                    state->write()->prepare_catalogue_successor(transfer::move(args),
                                                                transfer::move(done));
            });
    }
    OwnedSuccessorResult open_owned_successor(OwnedSuccessorOpening input) noexcept {
        if (input.limits.verify || !input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native successor preparation");
        return open_stream<OwnedSuccessorResult>(
            transfer::move(input), [](StateAccess state, OwnedSuccessorOpening args, auto done) {
                if (state->write()->compact_program_owned(args.attempt))
                    done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                           Extent::not_submitted,
                                                           "compact program owns successor")));
                else
                    state->write()->prepare_owned_successor(transfer::move(args),
                                                            transfer::move(done), false);
            });
    }
    HostBudgetOpening open_source_price(GenerateOpening input) noexcept {
        if (input.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter source count");
        auto price = input.seed.source_price;
        return open_measured_count(transfer::move(input), CountMode::compact_source, price);
    }

  private:
    template <class Done>
    static void open_bound_count_on_lane(StateAccess state, BoundRetainedCount input, Done done) {
        auto* seed = &input.seed;
        if (!seed->catalog || !seed->right || seed->catalog->endpoint != seed->endpoint ||
            seed->generation_call || !input.timeout_ms ||
            !state->write()->catalog_current(seed->catalog, seed->endpoint) ||
            !valid_measured_prefix(&input.projection, false, seed->active_input) ||
            (seed->right->policy.tool_choice != "none" &&
             seed->right->policy.tool_choice != "auto")) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native ordinary count binding changed")));
            return;
        }
        auto mount = state->write()->bound_mount(*seed->catalog);
        if (!mount) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native ordinary count route unavailable")));
            return;
        }
        auto wire = project_measured_input(seed->right, std::exchange(input.projection, {}));
        if (std::holds_alternative<Failure>(wire)) {
            done(HostBudgetOpening(std::get<Failure>(transfer::move(wire))));
            return;
        }
        HostAux args{{seed->endpoint, {}, input.timeout_ms},
                     AuxKind::count,
                     CountMode::generation,
                     0,
                     MountRequest(*transfer::move(mount)),
                     false,
                     {},
                     seed->catalog};
        state->write()->prepare_retained_scored_count(
            transfer::move(args), seed->terms, std::get<ir::RequestRef>(transfer::move(wire)),
            std::exchange(seed->right, {}), transfer::move(done));
    }
    template <class Opening>
    HostBudgetOpening open_measured_count(Opening input, CountMode mode,
                                          HostCountPolicy terms) noexcept {
        if (!input.seed.right || input.seed.endpoint != input.mount.endpoint() || !input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "retained count binding mismatch");
        if (!valid_measured_prefix(&input.projection, bool(input.left), input.seed.active_input))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid retained count prefix binding");
        HostAux args{{std::exchange(input.seed.endpoint, {}), {}, input.timeout_ms},
                     AuxKind::count,
                     mode,
                     0,
                     std::exchange(input.mount, {}),
                     input.poll,
                     std::exchange(input.left, {}),
                     std::exchange(input.seed.catalog, {})};
        if constexpr (requires { input.seed.generation_call; })
            args.generation_count_call.value = input.seed.generation_call;
        return open_count(transfer::move(args), terms, std::exchange(input.seed.right, {}),
                          std::exchange(input.projection, {}));
    }

    HostBudgetOpening open_count(HostAux request, HostCountPolicy terms, ir::RequestRef retained,
                                 CountProjection projection) noexcept {
        return open_stream<HostBudgetOpening>(
            transfer::move(request),
            ff_static::bind_once(
                [terms](auto retained, auto projection, StateAccess state, HostAux args,
                        auto done) {
                    auto original = retained;
                    if (retained) {
                        auto wire = project_measured_input(transfer::move(retained),
                                                           transfer::move(projection));
                        if (std::holds_alternative<Failure>(wire)) {
                            done(HostBudgetOpening(std::get<Failure>(transfer::move(wire))));
                            return;
                        }
                        auto right = std::get<ir::RequestRef>(transfer::move(wire));
                        state->write()->prepare_retained_scored_count(
                            transfer::move(args), terms, transfer::move(right),
                            transfer::move(original), transfer::move(done));
                        return;
                    }
                    state->write()->prepare_retained_scored_count(
                        transfer::move(args), terms, transfer::move(retained),
                        transfer::move(original), transfer::move(done));
                },
                transfer::move(retained), transfer::move(projection)));
    }

  public:
    HostObservation next(HostNumber number) noexcept {
        return next_observed(number).raw();
    }
    HOST_OPERATION(recover_transform, HostRecoveryTransform, Observed, not_submitted)
    HOST_OPERATION(next_observed, HostNumber, Observed, unknown)
    HOST_OPERATION(cancel, HostNumber, CancelResult, unknown)
    HOST_OPERATION(close, HostNumber, CloseResult, unknown)
    HOST_OPERATION(accept_stream, HostNumber, CloseResult, unknown)
    HOST_OPERATION(drop_keepalive, HostDropKeepalive, CloseResult, not_submitted)
    HOST_OPERATION(activate_endpoint, std::string, CloseResult, not_submitted)
    HOST_OPERATION(user_selected, HostAccessSelection, AccessSelectionResult, not_submitted)
    HOST_OPERATION(retire_cache_turn, RetireCacheTurn, CacheRetireResult, not_submitted)
    HOST_OPERATION(count, HostRequest, CountResult, not_submitted)
    HOST_OPERATION(compact, HostCompact, CompactResult, not_submitted)
#undef HOST_OPERATION
};
}
