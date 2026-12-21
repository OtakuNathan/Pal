#pragma once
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
#include "../execution/owner_cell.hpp"
#include "../detail/blocking_replies.hpp"
#include <portal/extensions/flux_foundry/async.h>
#if __has_include(<flux_foundry/executor/uv_executor.h>)
#include <flux_foundry/executor/uv_executor.h>
#else
#include <executor/uv_executor.h>
#endif
#include <uv.h>
#include <atomic>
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
    result.ir_error = error.kind;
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
decode_host_request(std::string value, ir::MessageBatch right = {}, ir::ToolBatch tools = {},
                    ir::FrozenInput input = {}, std::vector<replay::MessageSlot> slots = {},
                    std::optional<ir::ResolvedPolicy> policy = {}, ir::ActiveInput active = {}) {
    auto decoded =
        replay::decode_request_envelope(value, std::move(slots), std::move(right), std::move(tools),
                                        std::move(input), policy, std::move(active));
    if (auto* error = std::get_if<ir::Error>(&decoded))
        return request_failure(*error);
    return std::get<ir::RequestRef>(std::move(decoded));
}
[[noreturn]] inline void host_invariant(char const* message) noexcept {
    std::fputs(message, stderr);
    std::fputc('\n', stderr);
    std::terminate();
}
struct HostStreamMachine final : jacquard::ModelHostStreamPhase::Machine<HostStreamMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, HostStreamMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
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
        return ir::tool_definitions(request->tools).empty() &&
               request->policy.tool_choice == "none";
    return request->policy.tool_choice == "none" || request->policy.tool_choice == "auto";
}
inline bool valid_semantic_compact_tools(ir::ToolBatch const& tools,
                                         std::string_view choice) noexcept {
    if (ir::tool_definitions(tools).empty())
        return choice == "none";
    return tools && tools->unique_names && (choice == "auto" || choice == "none");
}
struct HumanUsageEvidence {
    usage::Identity identity;
    Extent extent = Extent::unknown;
    std::optional<usage::Facts> facts;
    bool success = false, invalid = false;
    std::optional<reminder::Capture> reminder;
    bool capture_requested = false;
    std::string cache_turn;
    std::optional<RetireCacheTurn> compact_retirement;
    std::optional<keepalive::Usage> paid_usage;
    std::string actual_provider;
};
[[nodiscard]] inline usage::Facts human_usage_facts(ir::Usage const& v) {
    return {v.input_tokens,
            v.uncached_input_tokens,
            v.cached_input_tokens,
            v.cache_write_input_tokens,
            v.output_tokens,
            v.reasoning_tokens,
            v.reasoning_tokens_reported,
            v.cost,
            v.reported,
            v.input_accounting == "unknown",
            v.usage_anomaly,
            v.reported_fields};
}
class HostStreams {
    struct AssistantStream {
        ir::AssistantPreviewRef preview{};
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
        RecoveryBindingRef recovery_binding;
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
                    if (auto* receipt = std::get_if<compact::CountReceipt>(&result))
                        return *receipt;
                    return std::move(std::get<Failure>(result));
                }
            },
            terms);
    }
    template <class Receipt>
    static Receipt settle_failed_count(HostCountPolicy terms, Failure failure) noexcept {
        if (auto* budget_terms = std::get_if<budget::CountTerms>(&terms)) {
            auto settled = budget::settle_count_failure(*budget_terms, std::move(failure));
            if (auto* receipt = std::get_if<budget::CountSettlement>(&settled))
                return Receipt(std::move(*receipt));
            return Receipt(std::move(std::get<Failure>(settled)));
        }
        return Receipt(std::move(failure));
    }
    std::optional<HostNumber>
    prepare(BoundService service, bool poll, std::optional<HostCountPolicy> terms = {},
            std::optional<compact::AttemptId> submission = {}, std::string cache_turn = {},
            std::string capture_endpoint = {}, HostNumber heartbeat_token = {},
            std::string recovery_endpoint = {}, std::optional<Generate> origin = {},
            std::optional<RecoveryPermit> continuation = {},
            std::optional<budget::RecoverySeed> recovery_seed = {},
            std::optional<RecoveryCountBinding> recovery_count = {},
            std::optional<LeftAccess> recovery_left = {},
            std::optional<LeftAccess> capture_left = {},
            std::optional<anchor::Candidate> candidate = {}, HostNumber generation_count_call = {},
            std::optional<HumanUsageEvidence> human = {}) {
        if (!service || !next_ || entries_.size() >= capacity_)
            return {};
        auto number = next_++;
        auto compact_effect = submission;
        if (!compact_effect && terms)
            if (auto* count = std::get_if<compact::CountTerms>(&*terms))
                compact_effect = count->attempt;
        if (compact_effect && !compacts.open_physical(*compact_effect, number))
            return {};
        auto [where, inserted] = entries_.try_emplace(number);
        if (!inserted)
            host_invariant("native model stream identity reused");
        where->second.service = std::move(service);
        where->second.poll = poll;
        where->second.cache_turn = std::move(cache_turn);
        where->second.capture_endpoint = std::move(capture_endpoint);
        where->second.heartbeat_token = heartbeat_token;
        where->second.recovery_endpoint = std::move(recovery_endpoint);
        where->second.recovery_origin = std::move(origin);
        where->second.recovery_attempt = std::move(continuation);
        where->second.generation_call = {
            recovery_seed && recovery_seed->facts ? recovery_seed->facts->generation_call : 0};
        where->second.generation_count_call = generation_count_call;
        where->second.recovery_seed = std::move(recovery_seed);
        where->second.recovery_count = std::move(recovery_count);
        where->second.recovery_left = std::move(recovery_left);
        where->second.capture_left = std::move(capture_left);
        where->second.host_anchor_only = candidate && !candidate->context.provider_scope;
        where->second.anchor_candidate = std::move(candidate);
        where->second.human = std::move(human);
        if (terms)
            where->second.payload.emplace<HostCountPolicy>(*terms);
        if (submission)
            where->second.payload.emplace<compact::AttemptId>(*submission);
        return HostNumber{number};
    }
    void publish(HostNumber number, StreamId lower, bool logical_retry = false) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() || (!lower.value && !logical_retry) ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Publish>())
            host_invariant("native model stream publication invariant");
        found->second.lower = lower;
    }
    void anchor_prepared(HostNumber number, GenerationEvidence const& evidence) {
        auto found = entries_.find(number.value);
        if (found == entries_.end())
            host_invariant("native anchor receipt lost stream");
        auto& entry = found->second;
        if (entry.human && entry.human->reminder)
            entry.human->reminder = reminder::prepared(std::move(*entry.human->reminder), evidence);
        if (!entry.anchor_candidate)
            return;
        entry.anchor_read.reset();
        entry.anchor_attempt =
            anchors.prepared(number.value, *entry.anchor_candidate, evidence, anchor::now());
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
        for (auto& [id, entry] : entries_)
            if (entry.anchor_candidate && entry.anchor_candidate->endpoint == endpoint) {
                entry.anchor_candidate.reset();
                entry.anchor_attempt.reset();
                entry.anchor_read.reset();
            }
    }
    Observed retry_joined(HostNumber number, StreamId lower,
                          std::unique_ptr<AttemptNotice> value) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() || !value ||
            !found->second.phase.dispatch<HostStreamMachine::Event::PullJoined>())
            host_invariant("native logical retry observation join invariant");
        found->second.lower = lower;
        if (auto* opened = std::get_if<AttemptOpened>(value.get()))
            anchor_prepared(number, opened->evidence);
        return Observed(std::move(value));
    }
    void replace_lower(HostNumber number, StreamId lower) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            found->second.phase.state() != HostStreamMachine::State::Pulling)
            host_invariant("native retry lower publication invariant");
        found->second.lower = lower;
    }
    void refuse(HostNumber number) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Refuse>())
            host_invariant("native model stream refusal invariant");
        if (auto& attempt = found->second.recovery_attempt;
            attempt && !attempt->binding->finish(attempt->ticket))
            host_invariant("native recovery refusal ticket changed");
        if (auto& count = found->second.recovery_count;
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
        auto& entry = found->second;
        if (entry.poll != poll)
            return host_failure(FailureKind::unavailable, Extent::unknown,
                                "native model pull authority mismatch");
        if (!entry.phase.dispatch<HostStreamMachine::Event::BeginPull>())
            return host_failure(FailureKind::unavailable, Extent::unknown,
                                "native model pull already active");
        return HostStreamAccess{entry.service, entry.lower, entry.poll, entry.heartbeat_token};
    }
    void authorize_heartbeat(HostNumber number) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            found->second.phase.state() != HostStreamMachine::State::Pulling)
            host_invariant("native heartbeat first pull authority");
        found->second.heartbeat_token = {};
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
        if (auto& count = found->second.recovery_count; count) {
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
                return HostObservation(std::move(failed));
            }
            return HostObservation(std::move(value));
        }
        if (auto* terms = std::get_if<HostCountPolicy>(&found->second.payload)) {
            if (found->second.generation_count_call.value &&
                !std::holds_alternative<Activity>(value)) {
                if (found->second.generation_count_seen)
                    return invalid("native generation count terminal already observed");
                found->second.generation_count_seen = true;
            }
            auto remember = [&entry = found->second](Observed result) -> Observed {
                if (entry.generation_count_call.value)
                    if (auto* settled = std::get_if<budget::CountSettlement>(&result))
                        entry.generation_count_admission = settled->admission;
                return result;
            };
            if (auto* count = std::get_if<Counted>(&value))
                return remember(
                    settle_count<Observed>(*terms, count->input_tokens, Extent::submitted));
            if (auto* failure = std::get_if<Failure>(&value))
                return remember(settle_failed_count<Observed>(*terms, std::move(*failure)));
            if (std::holds_alternative<Activity>(value) || std::holds_alternative<Cancelled>(value))
                return HostObservation(std::move(value));
            return invalid("unexpected observation for budget count");
        }
        if (auto& human = found->second.human; human) {
            if (auto* completed = std::get_if<Completed>(&value)) {
                human->extent = Extent::submitted;
                if (!completed->response || completed->response->provider_response_count != 1)
                    human->invalid = true;
                else {
                    human->facts = human_usage_facts(completed->response->usage);
                    human->success = completed->response->finish_reason != ir::Finish::error;
                    if (human->capture_requested && human->success) {
                        human->paid_usage = reminder::paid_usage(completed->response->usage);
                        human->actual_provider = completed->response->actual_provider;
                    }
                }
            } else if (auto* proposal = std::get_if<CompactionProposal>(&value)) {
                human->extent = Extent::submitted;
                if (!proposal->normalized_usage)
                    human->invalid = true;
                else {
                    human->facts = human_usage_facts(*proposal->normalized_usage);
                    human->success = true;
                }
            } else if (auto* failure = std::get_if<Failure>(&value)) {
                if (human->extent != Extent::submitted || failure->extent == Extent::submitted)
                    human->extent = failure->extent;
                if (failure->evidence.usage)
                    human->facts = human_usage_facts(*failure->evidence.usage);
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
            if (auto* proposal = std::get_if<CompactionProposal>(&value)) {
                auto joined = compacts.settle_submission(*attempt, *proposal);
                if (joined.step.action != compact::Action::verify_successor)
                    return invalid(joined.step.diagnostic);
                if (joined.marker.value)
                    return OwnedCompactProposal{std::move(joined.output), std::move(joined.marker),
                                                std::move(proposal->usage),
                                                std::move(proposal->diagnostics)};
            } else if (!std::holds_alternative<Activity>(value) &&
                       !std::holds_alternative<Failure>(value) &&
                       !std::holds_alternative<Cancelled>(value))
                return invalid("unexpected observation for compact submission");
            return HostObservation(std::move(value));
        }
        auto& entry = std::get<AssistantStream>(found->second.payload);
        std::optional<ir::AssistantDelta> delta;
        ir::AssistantDeltaRef linked_call;
        if (auto* text = std::get_if<TextDelta>(&value))
            delta.emplace(ir::Text{text->text});
        else if (auto* reasoning = std::get_if<ReasoningDelta>(&value))
            delta.emplace(ir::Reasoning{reasoning->text, reasoning->redacted});
        else if (auto* tool = std::get_if<ToolDelta>(&value)) {
            auto existing = entry.calls.find(tool->call.call_id);
            if (existing != entry.calls.end()) {
                auto const& prior = std::get<ir::ToolCall>(*existing->second);
                if (prior.name != tool->call.name ||
                    !budget::python_equal(prior.arguments, tool->call.arguments))
                    return invalid("native tool call changed after observation");
                return HostObservation(Activity{});
            }
            delta.emplace(tool->call);
        } else if (auto* item = std::get_if<ItemCommitted>(&value)) {
            auto existing = entry.items.find(item->item_id);
            if (existing != entry.items.end()) {
                if (existing->second != item->kind)
                    return invalid("native item changed kind");
                return HostObservation(Activity{});
            }
            if (item->tool_call_id) {
                auto call = entry.calls.find(*item->tool_call_id);
                if (call != entry.calls.end())
                    linked_call = call->second;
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
            HostObservation result(std::move(value));
            if (auto* complete = std::get_if<Completed>(&result.value);
                found->second.anchor_attempt && complete && complete->response &&
                complete->response->finish_reason != ir::Finish::error)
                found->second.anchor_read = anchor::read_fact(complete->response->usage);
            if (auto& attempt = found->second.recovery_attempt; attempt) {
                if (auto* completed = std::get_if<Completed>(&result.value);
                    completed && !attempt->binding->accept(attempt->ticket, completed->response))
                    host_invariant("native recovery response ticket changed");
            }
            if (auto* completed = std::get_if<Completed>(&result.value);
                completed && completed->response && found->second.recovery_origin &&
                (completed->response->finish_reason == ir::Finish::length ||
                 (found->second.recovery_seed && found->second.recovery_seed->facts &&
                  found->second.recovery_seed->facts->context))) {
                result.recovery = std::make_shared<RecoveryBinding const>(
                    recovery_owner_, found->second.service,
                    std::move(found->second.recovery_endpoint),
                    std::move(*found->second.recovery_origin), completed->response,
                    std::move(found->second.recovery_seed), std::move(found->second.recovery_left));
                found->second.recovery_origin.reset();
                found->second.recovery_binding = result.recovery;
            }
            return result;
        }
        auto sealed = ir::NativeValues::seal_assistant_delta(std::move(*delta));
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return invalid(error->diagnostic);
        auto pin = std::move(std::get<ir::AssistantDeltaRef>(sealed));
        auto appended = ir::NativeValues::append_assistant_preview(entry.preview, pin);
        if (auto* error = std::get_if<ir::Error>(&appended))
            return invalid(error->diagnostic);
        if (auto* tool = std::get_if<ToolDelta>(&value))
            entry.calls.emplace(tool->call.call_id, pin);
        else if (auto* item = std::get_if<ItemCommitted>(&value))
            entry.items.emplace(item->item_id, item->kind);
        entry.preview = std::move(std::get<ir::AssistantPreviewRef>(appended));
        return HostObservation(std::move(value), std::move(pin), entry.preview, entry.items.size(),
                               std::move(linked_call));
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
    LogicalJoinReceipt join(HostNumber number, bool accepted = false) noexcept {
        auto found = entries_.find(number.value);
        if (found == entries_.end() ||
            !found->second.phase.dispatch<HostStreamMachine::Event::Join>())
            host_invariant("native model stream join invariant");
        if (accepted && found->second.anchor_attempt && found->second.anchor_read)
            anchors.observe(std::move(*found->second.anchor_attempt), *found->second.anchor_read,
                            anchor::now());
        if (found->second.recovery_binding)
            found->second.recovery_binding->joined();
        if (auto& attempt = found->second.recovery_attempt;
            attempt && !attempt->binding->finish(attempt->ticket))
            host_invariant("native recovery physical join ticket changed");
        if (auto& count = found->second.recovery_count;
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
        for (auto const& [id, entry] : entries_)
            if (entry.phase.state() == HostStreamMachine::State::Open ||
                entry.phase.state() == HostStreamMachine::State::Pulling)
                ids.push_back({id});
        return ids;
    }
    bool empty() const noexcept {
        return entries_.empty();
    }
};
class HostHttp final : public HttpIo {
    std::unique_ptr<http::Pool> pool_;

  public:
    explicit HostHttp(std::unique_ptr<http::Pool> pool) : pool_(std::move(pool)) {}
    http::Admission submit(http::Request request) noexcept override {
        return pool_->submit(std::move(request));
    }
    http::NextAdmission next(http::RequestId id, http::ReceiverPin receiver) noexcept override {
        return pool_->next(id, std::move(receiver));
    }
    bool cancel(http::RequestId id) noexcept override {
        return pool_->cancel(id);
    }
    void shutdown() noexcept {
        pool_->shutdown();
    }
};
class HostWireStorage final : public ExchangeStorage {
  public:
    http::UploadChunk seal(std::string bytes) override {
        return http::Pool::seal_upload_text_chunk(std::move(bytes));
    }
    std::unique_ptr<http::UploadArena> reserve_upload(std::size_t capacity) override {
        if (!capacity)
            return {};
        std::shared_ptr<char[]> bytes(new (std::nothrow) char[capacity]);
        if (!bytes)
            return {};
        return std::make_unique<http::UploadArena>(std::move(bytes), capacity);
    }
};
class ModelHostState {
    using Executor = flux_foundry::uv_executor;
    using Task = flux_foundry::task_wrapper_sbo;
    struct PoolBinding {
        bool direct;
        std::string ca;
        std::weak_ptr<HostHttp> value;
    };
    using PoolIndex = std::map<std::string, PoolBinding, std::less<>>;
    struct Mounted {
        MountPin source;
        std::optional<replay::CatalogBinding> catalog;
    };
    using MountIndex = std::map<std::string, Mounted, std::less<>>;
    static bool same_mount_catalog(std::optional<replay::CatalogBinding> const& a,
                                   std::optional<replay::CatalogBinding> const& b) noexcept {
        if (!a || !b)
            return !a && !b;
        return a->owner == b->owner && a->generation == b->generation &&
               a->endpoint == b->endpoint && a->digest == b->digest;
    }
    uv_loop_t& loop_; // owner-local libuv lifetime, no caller borrow
    Executor& ff_;
    settings::Store settings_;
    settings::SelectionService selection_;
    EndpointConfigurationService endpoint_configuration_;
    std::optional<EndpointConfigurationService::Plan> pending_catalog_;
    HostCatalogReceipt fail_catalog(Failure failure) {
        auto receipt = std::move(pending_catalog_->receipt);
        receipt.code = HostCatalogCode::effect;
        receipt.failure = std::move(failure);
        pending_catalog_.reset();
        return receipt;
    }
    struct PendingSelection {
        HostSelectionPrepare request;
        control::SelectionCommit ledger;
        HostSelectionReceipt receipt;
        explicit PendingSelection(HostSelectionPrepare value)
            : request(std::move(value)),
              ledger({request.expected_active.value_or(""), request.access.input.endpoint,
                      request.level, request.digest, request.generation}) {}
    };
    std::unique_ptr<PendingSelection> pending_selection_;
    std::uint64_t next_selection_ticket_ = 1;
    HostSelectionReceipt fail_selection(HostSelectionCode code, std::optional<Failure> failure = {},
                                        settings::SelectionReceipt setting = {}) {
        auto result = std::move(pending_selection_->receipt);
        (void)pending_selection_->ledger.settle(control::SelectionEffect::fail);
        pending_selection_.reset();
        result.code = code;
        result.ticket = 0;
        result.failure = std::move(failure);
        result.setting = std::move(setting);
        return result;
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
    void settle_generation_opening(HostNumber call, HostGenerateResult const& result) noexcept {
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() ||
            !std::holds_alternative<generation_call::OpeningCredit>(found->second.root_effect))
            host_invariant("native generation opening credit changed");
        if (auto* opened = std::get_if<HostOpened>(&result)) {
            if (!opened->id.value)
                host_invariant("native generation opening omitted carrier");
            found->second.root_effect = opened->id;
        } else
            found->second.root_effect = std::monostate{};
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
        found->second.root_effect = std::monostate{};
    }
    void join_generation_effect(LogicalJoinReceipt receipt, HostNumber number) noexcept {
        join_generation_carrier(receipt.root, number);
        if (!receipt.count.value)
            return;
        auto found = generation_calls_.find(receipt.count.value);
        if (found == generation_calls_.end() || !found->second.budget.busy() ||
            found->second.budget.carrier.value != number.value)
            host_invariant("native generation count join changed identity");
        auto& gate = found->second.budget;
        gate.carrier = {};
        if (!gate.verdict(receipt.admission))
            host_invariant("native generation count join omitted verdict");
    }
    void settle_generation_count_opening(HostNumber call,
                                         HostBudgetOpening const& result) noexcept {
        if (!call.value)
            return;
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() || !found->second.budget.busy() ||
            found->second.budget.carrier.value)
            host_invariant("native generation count opening credit changed");
        auto& gate = found->second.budget;
        if (auto* opened = std::get_if<HostOpened>(&result)) {
            if (!opened->id.value)
                host_invariant("native count omitted carrier");
            gate.carrier = opened->id;
            return;
        }
        auto* settled = std::get_if<budget::CountSettlement>(&result);
        if (!gate.verdict(settled ? settled->admission : std::nullopt))
            host_invariant("native generation count opening refused verdict");
    }
    void release_generation_recovery(HostNumber call, HostNumber recovery) noexcept {
        if (!call.value)
            return;
        auto found = generation_calls_.find(call.value);
        if (found == generation_calls_.end() || found->second.recovery.value != recovery.value)
            host_invariant("native generation recovery credit changed");
        found->second.recovery = {};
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
        std::optional<PaidSource> source;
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
        std::optional<HostNumber> stream;
        std::optional<ir::Usage> usage;
        std::optional<unsigned> head;
        std::string provider, rejection;
        bool completed = false, stop = false;
        PaidHeartbeatReceipt receipt;
    };
    std::unique_ptr<PaidWork> paid_work_;
    std::optional<Task> paid_drain_;
    reminder::Book reminders_;

    std::shared_ptr<HostWireStorage> storage_ = std::make_shared<HostWireStorage>();
    std::shared_ptr<HostSocketPool> socket_pool_;
    std::shared_ptr<security::HostSecretPort> secrets_;
    std::optional<security::SecretStoreSetup> secret_setup_;
    execution::OwnerCell<PoolIndex> pools_;
    execution::OwnerCell<MountIndex> mounts_;
    Registry registry_;
    struct RetrySlot {
        retry::Attempt attempt;
        std::unique_ptr<AttemptNotice> pending;
        HostNumber timer{};
        RetrySlot(BoundService service, Generate command, RetryOptions options)
            : attempt(std::move(service), std::move(command), options.limit, options.entropy) {}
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
        recovery::Transaction transaction;
        std::optional<Completed> transformed;
        bool busy = false; // one outstanding FF effect credit, not a lifecycle phase
        HostNumber generation_call;
        RecoveryProgram(RecoveryBindingRef pin, recovery_policy::Input policy,
                        RecoveryFragment first, bool discard, HostNumber call)
            : binding(std::move(pin)), transaction(policy, std::move(first), discard),
              generation_call(call) {}
    };
    std::map<std::uint64_t, std::unique_ptr<RecoveryProgram>> recovery_programs_;
    std::uint64_t next_recovery_program_ = 1;
    using RecoveryDone = std::function<void(HostRecoveryProgramResult)>;
    RecoveryProgram* recovery_program(HostNumber id) noexcept {
        auto found = recovery_programs_.find(id.value);
        return found == recovery_programs_.end() ? nullptr : found->second.get();
    }
    execution::OwnerCell<HostStreams> streams_;
    execution::OwnerCell<LeftTable> lefts_;
    execution::OwnerCell<budget::Book> budgets_;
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
    };
    execution::OwnerCell<KeepaliveState> keepalive_;
    void invalidate_keepalive_endpoint(std::string_view endpoint) {
        keepalive_.write([endpoint](KeepaliveState& value) {
            if (value.slot && value.slot->endpoint == endpoint)
                value.slot.reset();
        });
    }
    void abandon_keepalive() {
        keepalive_.write([](KeepaliveState& value) { value = {}; });
    }
    bool left_current(std::optional<LeftAccess> left) {
        return !left || lefts_.read([left = std::move(*left)](LeftTable const& values) {
            return values.current(left);
        });
    }
    bool heartbeat_current(HostNumber token) {
        auto slot =
            keepalive_.read([token](KeepaliveState const& value) -> std::optional<KeepaliveSlot> {
                if (!value.slot || value.slot->token.value != token.value)
                    return {};
                return value.slot;
            });
        return slot && registry_.bind(slot->endpoint).same_generation(slot->service) &&
               left_current(slot->left);
    }
    // Retired-turn admission guard survives even a replacement SO. The
    // economic implementation's own scope book is not replicated here.
    struct ClosedCacheTurns {
        std::set<std::string, std::less<>> turns;
        std::deque<std::string> order;
        void insert(std::string const& turn) {
            if (!turns.insert(turn).second)
                return;
            order.push_back(turn);
            if (order.size() > 256) {
                turns.erase(order.front());
                order.pop_front();
            }
        }
    };
    execution::OwnerCell<ClosedCacheTurns> closed_cache_turns_;
    bool cache_turn_closed(std::string_view turn) {
        return !turn.empty() && closed_cache_turns_.read([turn](auto const& guard) {
            return guard.turns.contains(turn);
        });
    }
    struct DrainWaiter {
        HostNumber number;
        Task resume;
    };
    execution::OwnerCell<std::optional<DrainWaiter>> drain_waiter_;
    std::size_t capacity_;
    // One immutable blueprint per operation result type, borrowed for every
    // Portal invocation. The .so lifetime is still pinned by BoundInvocation,
    // and each FF runner receives a fresh owning invocation value.
    template <class R>
    static constexpr auto invocation_flow =
        flux_foundry::make_blueprint<BoundInvocation<R>, portal::async_error>() |
        ff_static::await_inline<portal::ff::invocation_awaitable<BoundInvocation<R>>>() |
        flux_foundry::end();
    template <class R, class Handler> struct InlineInvocationReceiver {
        using value_type = flux_foundry::result_t<R, portal::async_error>;
        Handler handler;
        void emplace(value_type&& value) noexcept {
            handler(std::move(value));
        }
    };
    // Move-only continuations live in reusable owner cells. FF's required
    // noexcept-copyable receiver contains just the exact ticket, not a
    // shared handler. Take the handler before resuming any next BP.
    struct InvocationTicket {
        std::size_t slot;
        std::uint64_t incarnation;
    };
    using InvocationValue = ::pal::native_v1::detail::ReplyValue<1024>;
    struct InvocationSlot {
        std::uint64_t incarnation = 0;
        std::optional<InvocationValue> value;
    };
    execution::OwnerCell<std::vector<InvocationSlot>> invocation_slots_;
    std::uint64_t next_invocation_ = 1;
    template <class R, class Handler> struct TicketInvocationReceiver {
        using value_type = flux_foundry::result_t<R, portal::async_error>;
        ModelHostState* owner;
        InvocationTicket ticket;
        void emplace(value_type&& result) noexcept {
            auto handler = owner->invocation_slots_.write([ticket = ticket](auto& slots) {
                if (ticket.slot >= slots.size())
                    host_invariant("native invocation ticket outside registry");
                auto& slot = slots[ticket.slot];
                if (!slot.value || slot.incarnation != ticket.incarnation)
                    host_invariant("native invocation ticket not owned");
                auto handler = std::move(*slot.value).template take<Handler>();
                slot.value.reset();
                return handler;
            });
            handler(std::move(result));
        }
    };
    template <class R, class Done>
    void invoke(BoundInvocation<R> operation, Extent extent, Done done) {
        // This refusal precedes Portal submission, including for pull/close.
        if constexpr (!std::is_nothrow_copy_constructible_v<Done>) {
            if (next_invocation_ == std::numeric_limits<std::uint64_t>::max()) {
                done(R(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native invocation ticket exhausted")));
                return;
            }
        }
        auto handler = [extent, done = std::move(done)](
                           flux_foundry::result_t<R, portal::async_error> value) mutable noexcept {
            if (value.has_value())
                done(std::move(value).value());
            else
                done(R(portal_failure(std::move(value).error(), extent)));
        };
        using Handler = decltype(handler);
        if constexpr (std::is_nothrow_copy_constructible_v<Handler>) {
            auto runner = flux_foundry::make_fast_runner_view(
                invocation_flow<R>, InlineInvocationReceiver<R, Handler>{std::move(handler)});
            runner(std::move(operation));
        } else {
            auto ticket = invocation_slots_.write(
                [id = next_invocation_++, handler = std::move(handler)](auto& slots) mutable {
                    auto it = std::find_if(slots.begin(), slots.end(),
                                           [](auto const& slot) { return !slot.value; });
                    auto index = static_cast<std::size_t>(it - slots.begin());
                    if (it == slots.end())
                        slots.emplace_back();
                    slots[index].incarnation = id;
                    slots[index].value.emplace(std::move(handler));
                    return InvocationTicket{index, id};
                });
            auto runner = flux_foundry::make_fast_runner_view(
                invocation_flow<R>, TicketInvocationReceiver<R, Handler>{this, ticket});
            runner(std::move(operation));
        }
    }
    void defer(Task task) noexcept {
        if (ff_.try_dispatch_batch(&task, 1) != 1)
            host_invariant("native model drain continuation admission invariant");
    }
    template <class F> void defer(F fn) noexcept {
        defer(Task{std::move(fn)});
    }
    void shutdown_pools() {
        socket_pool_->shutdown();
        auto live = pools_.read([](PoolIndex const& index) {
            std::vector<std::shared_ptr<HostHttp>> values;
            for (auto const& [key, entry] : index)
                if (auto value = entry.value.lock())
                    values.push_back(std::move(value));
            return values;
        });
        for (auto const& pool : live)
            pool->shutdown();
    }
    struct Drain {
        std::vector<HostNumber> ids;
        std::size_t index = 0;
        virtual void finish(RegistryJoin) noexcept = 0;
        virtual ~Drain() = default;
    };
    template <class Done> struct DrainCompletion final : Drain {
        Done done;
        explicit DrainCompletion(Done value) : done(std::move(value)) {}
        void finish(RegistryJoin result) noexcept override {
            done(result);
        }
    };
    // A host has exactly one final drain. Its owner retains the state until
    // the existing lower joins complete; FF callbacks need no lifetime pin.
    execution::OwnerCell<std::unique_ptr<Drain>> drain_;
    void advance() {
        auto next = drain_.read([](auto const& batch) -> std::optional<HostNumber> {
            if (!batch)
                host_invariant("native model drain missing");
            if (batch->index == batch->ids.size())
                return {};
            return batch->ids[batch->index];
        });
        if (!next) {
            auto result = registry_.shutdown();
            socket_pool_->shutdown();
            if (!result) {
                // Disowned caller: no further wire operations are admitted.
                // Shut down lower pools and retain/quarantine any image that
                // cannot prove its own semantic join.
                shutdown_pools();
            }
            auto finished = drain_.write([](auto& batch) { return std::move(batch); });
            finished->finish(result);
            return;
        }
        auto id = *next;
        if (streams_.read([id](HostStreams const& streams) { return streams.pulling(id); })) {
            // Wait for the exact existing Portal completion, not a duplicate pull.
            drain_waiter_.write([this, id](auto& slot) {
                if (slot)
                    host_invariant("native model drain waiter reused");
                slot.emplace(DrainWaiter{id, Task{[this]() noexcept { advance(); }}});
            });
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
        drain_.write([](auto& batch) { ++batch->index; });
        close(id, [this](CloseResult result) noexcept {
            if (std::holds_alternative<Failure>(result))
                std::fputs("native model host: abandoned stream close unresolved\n", stderr);
            // Never collect an image on its own completion callback stack.
            defer([this]() noexcept { advance(); });
        });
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
                batch->done(CloseResult(std::move(*batch->error)));
            else
                batch->done(CloseResult(Joined{}));
            return;
        }
        auto operation = batch->services[batch->index++].deactivate_transport({});
        invoke(std::move(operation), Extent::not_submitted,
               [this, batch = std::move(batch)](CloseResult result) mutable noexcept {
                   if (auto* error = std::get_if<Failure>(&result); error && !batch->error)
                       batch->error = std::move(*error);
                   auto refused = batch->done;
                   Task continuation{[this, batch = std::move(batch)]() mutable noexcept {
                       retire_transports(std::move(batch));
                   }};
                   if (ff_.try_dispatch_batch(&continuation, 1) != 1)
                       refused(
                           CloseResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "transport retirement continuation refused")));
               });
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
        CacheRetirement(std::uint64_t id, RetireCacheTurn input, std::vector<BoundService> values)
            : incarnation(id), command(std::move(input)), services(std::move(values)) {}
        virtual void finish(CacheRetireResult) noexcept = 0;
        virtual ~CacheRetirement() = default;
    };
    template <class Done> struct CacheRetirementCompletion final : CacheRetirement {
        Done done;
        CacheRetirementCompletion(std::uint64_t id, RetireCacheTurn input,
                                  std::vector<BoundService> values, Done completion)
            : CacheRetirement(id, std::move(input), std::move(values)),
              done(std::move(completion)) {}
        void finish(CacheRetireResult result) noexcept override {
            done(std::move(result));
        }
    };
    // One preallocated slot per admitted host operation. Exact incarnation
    // prevents a stale continuation from acquiring a reused slot. No callback
    // owns the transaction or copies its completion.
    using CacheRetirements = std::vector<std::unique_ptr<CacheRetirement>>;
    execution::OwnerCell<CacheRetirements> cache_retirements_;
    std::uint64_t next_cache_retirement_ = 1;
    static void verify_cache_retirement(CacheRetirements const& slots,
                                        CacheRetirementTicket ticket) noexcept {
        if (ticket.slot >= slots.size() || !slots[ticket.slot] ||
            slots[ticket.slot]->incarnation != ticket.incarnation)
            host_invariant("native cache retirement ticket lost");
    }
    void finish_cache_retirement(CacheRetirementTicket ticket, CacheRetireResult result) noexcept {
        auto finished = cache_retirements_.write([ticket](auto& slots) {
            verify_cache_retirement(slots, ticket);
            return std::move(slots[ticket.slot]);
        });
        finished->finish(std::move(result));
    }
    void retire_next(CacheRetirementTicket ticket) {
        using Step = std::variant<BoundInvocation<CacheRetireResult>, CacheRetireResult>;
        auto next = cache_retirements_.write([ticket](auto& slots) -> Step {
            verify_cache_retirement(slots, ticket);
            auto& batch = *slots[ticket.slot];
            if (batch.index != batch.services.size())
                return batch.services[batch.index++].retire_cache_turn(batch.command);
            if (batch.error)
                return CacheRetireResult(std::move(*batch.error));
            return CacheRetireResult(CacheTurnRetired{batch.scopes});
        });
        if (auto* terminal = std::get_if<CacheRetireResult>(&next)) {
            finish_cache_retirement(ticket, std::move(*terminal));
            return;
        }
        invoke(
            std::move(std::get<0>(next)), Extent::not_submitted,
            [this, ticket](CacheRetireResult result) noexcept {
                cache_retirements_.write([ticket, result = std::move(result)](auto& slots) mutable {
                    verify_cache_retirement(slots, ticket);
                    auto& current = *slots[ticket.slot];
                    if (auto* retired = std::get_if<CacheTurnRetired>(&result)) {
                        if (retired->scopes >
                            std::numeric_limits<std::uint64_t>::max() - current.scopes) {
                            if (!current.error)
                                current.error =
                                    host_failure(FailureKind::protocol, Extent::not_submitted,
                                                 "native cache retirement extent");
                        } else
                            current.scopes += retired->scopes;
                    } else if (!current.error)
                        current.error = std::move(std::get<Failure>(result));
                });
                Task continuation{[this, ticket]() noexcept { retire_next(ticket); }};
                if (ff_.try_dispatch_batch(&continuation, 1) != 1) {
                    // Turn admission remains fenced; preserve the first real refusal.
                    auto error = cache_retirements_.write([ticket](auto& slots) {
                        verify_cache_retirement(slots, ticket);
                        return std::move(slots[ticket.slot]->error);
                    });
                    finish_cache_retirement(
                        ticket,
                        CacheRetireResult(
                            error ? std::move(*error)
                                  : host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                 "cache retirement continuation refused")));
                }
            });
    }

  public:
    ModelHostState(uv_loop_t& loop, Executor& ff, std::size_t capacity, RecoveryOwnerId owner)
        : loop_(loop), ff_(ff), endpoint_configuration_(owner.value()), delays_(&loop, capacity),
          socket_pool_(std::make_shared<HostSocketPool>(&loop, capacity)), recovery_owner_(owner),
          streams_(capacity, recovery_owner_), lefts_(capacity * 4), budgets_(256),
          capacity_(capacity), cache_retirements_(capacity) {}
    HostTextEndpointReceipt capture_text_endpoint(HostTextEndpointQuery value) const {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.capture_text_endpoint(std::move(value), selection_.active());
    }
    HostCatalogueBindingReceipt read_catalogue_binding(HostCatalogueRouteQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.catalogue_binding(std::move(value), selection_.active());
    }
    HostCatalogueRouteReceipt select_catalogue_route(HostCatalogueRouteQuery value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.select_route(std::move(value), selection_.active());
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
        if (auto* refused = std::get_if<HostCatalogueReminderReceipt>(&target))
            return std::move(*refused);
        auto observed =
            reminders_.apply({reminder::Action::snapshot,
                              {"pal:resident", std::get<std::string>(std::move(target))},
                              value.now});
        if (observed.code != reminder::Code::ok)
            return {HostCatalogCode::invalid};
        return {HostCatalogCode::ok, value.generation, HostCatalogueReminderReason::observed,
                std::move(observed)};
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
        return endpoint_configuration_.metadata_snapshot(std::move(value), selection_.active());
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
            cache.emplace(std::move(frozen.snapshot));
        }
        auto query =
            endpoint_configuration_.settings_capture(value.inventory, std::move(value.timestamp));
        if (!query)
            return {HostCatalogCode::invalid};
        auto receipt = selection_.apply(settings_, std::move(*query));
        if (receipt.view)
            receipt.view->route = endpoint_configuration_.effort_route(receipt.view->active);
        auto allowed =
            receipt.rejected_declaration
                ? endpoint_configuration_.selection_allowed(*receipt.rejected_declaration)
                : std::vector<std::string>{};
        return {HostCatalogCode::ok, std::move(receipt), std::move(allowed), std::move(cache)};
    }
    HostCatalogueOutputReceipt read_catalogue_output(HostCatalogueOutputQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.output_budget(std::move(value), selection_.active());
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
                endpoint_configuration_.settings_capture(true, std::move(value.timestamp));
            if (!capture)
                return {HostCatalogCode::invalid};
            queries = std::move(capture->entries);
        } else {
            auto route = endpoint_configuration_.select_route(
                {value.generation, std::move(value.preferred), false}, selection_.active());
            if (route.code != HostCatalogCode::ok)
                return {route.code};
            if (!route.endpoint)
                return {};
            auto query =
                endpoint_configuration_.effort_query(std::move(*route.endpoint), false, {});
            if (!query)
                return {HostCatalogCode::invalid};
            queries.push_back(std::move(*query));
        }
        HostCatalogueEffortReadReceipt result;
        result.entries.reserve(queries.size());
        for (auto& query : queries) {
            auto endpoint = query.endpoint;
            auto persist = query.persist;
            auto resolved = settings::resolve_effort(settings_, std::move(query));
            if (!resolved.storage) {
                result.storage = std::move(resolved.storage);
                break;
            }
            bool committed = resolved.declaration_valid && persist && resolved.needs_persistence &&
                             resolved.effective.has_value();
            if (resolved.storage.extent !=
                (committed ? settings::Extent::committed : settings::Extent::not_applied)) {
                result.storage = std::move(resolved.storage);
                result.storage.code = settings::Code::invalid;
                break;
            }
            if (!resolved.declaration_valid) {
                result.allowed = endpoint_configuration_.selection_allowed(endpoint);
                result.rejected = std::move(endpoint);
                break;
            }
            auto row = endpoint_configuration_.effort_entry(std::move(endpoint),
                                                            std::move(resolved.effective));
            if (!row)
                return {HostCatalogCode::invalid};
            result.entries.push_back(std::move(*row));
        }
        return result;
    }
    HostCatalogueEffortReceipt write_catalogue_effort(HostCatalogueEffortCommit value) noexcept {
        if (pending_catalog_ || pending_selection_)
            return {HostCatalogCode::busy};
        auto route = endpoint_configuration_.select_route(
            {value.generation, std::move(value.endpoint), false}, selection_.active());
        if (route.code != HostCatalogCode::ok)
            return {route.code};
        if (!route.endpoint)
            return {HostCatalogCode::invalid};
        auto levels = endpoint_configuration_.selection_levels(*route.endpoint);
        if (value.timestamp.empty() ||
            !endpoint_configuration_.selection_level(*route.endpoint, value.level))
            return {HostCatalogCode::invalid, std::move(route.endpoint), std::move(levels)};
        auto setting =
            selection_.apply(settings_, settings::Write{{settings::Kind::effort, *route.endpoint},
                                                        std::move(value.level),
                                                        std::move(value.timestamp)});
        return {HostCatalogCode::ok, std::move(route.endpoint), std::move(levels),
                std::move(setting)};
    }
    HostCatalogReplayReceipt catalog_replay_policy(HostCatalogReplayQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.replay_policy(std::move(value));
    }
    HostGenerationPolicyReceipt compile_catalog_policy(HostGenerationPolicyQuery value) noexcept {
        if (pending_catalog_)
            return {HostCatalogCode::busy};
        return endpoint_configuration_.compile_policy(
            std::move(value), [this](settings::EffortQuery query) {
                return settings::resolve_effort(settings_, std::move(query));
            });
    }
    bool catalog_current(std::optional<replay::CatalogBinding> value,
                         std::string_view endpoint) const noexcept {
        return !value || (!pending_catalog_ && value->endpoint == endpoint &&
                          endpoint_configuration_.matches(std::move(*value)));
    }
    [[nodiscard]] bool valid_handoff(replay::CatalogBinding const& source,
                                     HostPortableHandoff const& handoff) const noexcept {
        auto const& target = handoff.target;
        return source.owner == target.owner && source.generation == target.generation &&
               source.endpoint != target.endpoint && catalog_current(target, target.endpoint) &&
               compact_route(target).has_value() && bound_mount(target).has_value();
    }
    [[nodiscard]] std::optional<HostCompactRoute>
    compact_route(replay::CatalogBinding binding) const noexcept {
        if (pending_catalog_)
            return {};
        return endpoint_configuration_.compact_route(std::move(binding));
    }
    settings::Reply apply_settings(settings::Command value) noexcept {
        return settings_.apply(std::move(value));
    }
    settings::SnapshotReceipt snapshot_settings(settings::SnapshotCommand value) noexcept {
        return settings_.snapshot(std::move(value));
    }
    cache_configuration::Receipt configure_cache(cache_configuration::Command value) noexcept {
        auto writing = !value.patch.empty();
        auto request =
            cache_configuration::command(std::move(value.patch), std::move(value.timestamp));
        if (!request)
            return {{settings::Code::invalid}};
        return cache_configuration::complete(settings_.snapshot(std::move(*request)), writing);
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
        auto const& paid = *paid_carrier_;
        auto const& source = *paid.source;
        if (pending_catalog_ || pending_selection_ ||
            !endpoint_configuration_.matches(source.catalog) ||
            source.catalog.generation != plan->key.catalogue ||
            source.catalog.endpoint != plan->key.endpoint || paid.epoch != plan->key.epoch ||
            paid.binding != plan->key.binding)
            return Refusal::stale;
        if (!heartbeat_current({paid.token}))
            return Refusal::stale;
        auto account = keepalive_account_.apply(
            {keepalive::Action::snapshot, paid.account, paid.epoch, paid.binding, now});
        keepalive::DeadlineKey key{plan->key, paid.account, paid.token, source.turn};
        return keepalive::plan_deadline(std::move(settings), std::move(*plan), std::move(key),
                                        std::move(account), now);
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
        auto const& current = paid_carrier_->source->catalog;
        if (current.owner != binding.owner || current.generation != binding.generation ||
            current.endpoint != binding.endpoint || current.digest != binding.digest)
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
        auto const& permit = hot_claim_->permit;
        auto const& key = permit.key;
        const auto now = reminder::clock_now();
        if (now >= permit.expires_at || !hot_claim_matches(key) || pending_catalog_ ||
            pending_selection_ || !endpoint_configuration_.matches(paid_carrier_->source->catalog))
            return refused();
        // The Shape has consumed the physical carrier during its successful
        // opening. The Book claim remains ours until this exact first pull.
        // Re-read committed settings without requiring a new live carrier.
        auto configuration = configure_cache({});
        if (!configuration.storage || !configuration.current || !configuration.current->enabled ||
            configuration.current->mode != cache_configuration::Mode::keep_alive)
            return refused();
        auto observed = read_catalogue_reminder({key.anchor.catalogue, now});
        if (observed.code != HostCatalogCode::ok)
            return refused();
        auto estimate = reminder::plan_deadline(*configuration.current, observed.observation,
                                                observed.generation, now, reminder::clock_now());
        auto* plan = std::get_if<reminder::DeadlinePlan>(&estimate);
        if (!plan || plan->key != key.anchor)
            return refused();
        auto current =
            keepalive_account_.apply({keepalive::Action::valid, key.account, key.anchor.epoch,
                                      key.anchor.binding, reminder::clock_now()});
        if (!current.accepted || current.id != key.account ||
            current.expires != permit.expires_at ||
            !reminder::deadline_detail::at_least(std::to_string(current.target),
                                                 configuration.current->min_prefix_tokens))
            return refused();
        auto taken = keepalive_account({keepalive::Action::consume, key.account, key.anchor.epoch,
                                        key.anchor.binding, reminder::clock_now()});
        if (!taken.accepted || taken.id != key.account)
            return refused();
        hot_claim_.reset();
        return {};
    }
    HostCacheConfigurationObservation
    configure_cache_observed(cache_configuration::Command value) noexcept {
        auto configured = configure_cache(std::move(value));
        std::optional<HostCatalogueReminderReceipt> observed;
        std::optional<reminder::DeadlineResult> deadline;
        std::optional<keepalive::DeadlineResult> paid;
        if (configured.storage && configured.current) {
            const auto sampled = reminder::clock_now();
            const auto generation = endpoint_configuration_.generation();
            observed = read_catalogue_reminder({generation, sampled});
            const auto now = reminder::clock_now();
            if (observed->code == HostCatalogCode::ok && observed->generation == generation)
                deadline = reminder::plan_deadline(*configured.current, observed->observation,
                                                   generation, sampled, now);
            if (configured.current->mode == cache_configuration::Mode::keep_alive)
                paid = observed->code == HostCatalogCode::ok
                           ? observe_paid_deadline(*configured.current, deadline, now)
                           : keepalive::DeadlineResult(keepalive::DeadlineRefusal::unavailable);
        }
        return {std::move(configured), std::move(observed), std::move(deadline), std::move(paid)};
    }
    settings::SelectionReceipt selection_settings(settings::SelectionCommand value) noexcept {
        return selection_.apply(settings_, std::move(value));
    }
    [[nodiscard]] std::optional<MountPin>
    bound_mount(replay::CatalogBinding binding) const noexcept {
        if (pending_catalog_)
            return {};
        return endpoint_configuration_.bound_mount(std::move(binding));
    }
    endpoints::Inventory read_endpoint_catalog(endpoints::Query value) noexcept {
        return settings_.catalog(value);
    }
    endpoints::DeclarationInventory read_endpoint_declarations(endpoints::Query value) noexcept {
        return endpoints::decode_declarations(settings_.catalog(value));
    }
    endpoints::RevisionInventory
    read_endpoint_catalog_revision(endpoints::RevisionQuery value) noexcept {
        return settings_.catalog_revision(std::move(value));
    }

    settings::EffortResolution resolve_configured_effort(settings::EffortQuery value) noexcept {
        return settings::resolve_effort(settings_, std::move(value));
    }
    settings::EffortBatchResolution
    resolve_configured_effort_batch(settings::EffortBatchQuery value) noexcept {
        return settings::resolve_effort_batch(settings_, std::move(value));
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
               generation_calls_.find(id.value)->second.budget.unprepared();
    }
    bool seal_generation_budget(HostNumber id,
                                budget::PreparedGeneration const& prepared) noexcept {
        if (!id.value || !prepared.budget.count.plan.measured)
            return true;
        auto found = generation_calls_.find(id.value);
        if (found == generation_calls_.end() || !prepared.input || !prepared.input->recovery ||
            !prepared.input->recovery->facts)
            return false;
        auto const& policy = prepared.budget.count.plan.policy;
        auto const& seed = *prepared.input;
        if (!seed.catalog ||
            !can_prepare_generation_call(id, seed.endpoint, seed.catalog->generation) ||
            seed.recovery->facts->generation_call != id.value)
            return false;
        return found->second.budget.prepare(seed.right, seed.recovery->facts, bool(policy.terms),
                                            policy.admission);
    }
    bool claim_generation_call(HostNumber id, std::string_view endpoint, std::uint64_t generation,
                               budget::RecoveryFactsRef exact) noexcept {
        if (!admit_generation_call(id, endpoint, generation))
            return false;
        auto& call = generation_calls_.find(id.value)->second;
        if (!call.budget.ready(std::move(exact)))
            return false;
        if (!call.phase.dispatch<generation_call::Machine::Event::Start>())
            return false;
        call.root_effect = generation_call::OpeningCredit{};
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
                    auto route = select_catalogue_route(std::move(value.route));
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
                    auto endpoint = std::move(*route.endpoint);
                    generation_calls_.emplace(
                        id.value, generation_call::Call{
                                      {}, endpoint, generation, value.permit_refresh, vision});
                    return {Code::ok, Action::admitted, id, std::move(endpoint)};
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
                        auto& call = found->second;
                        if constexpr (std::is_same_v<T, GenerationCallResume>) {
                            if (call.phase.state() != generation_call::Machine::State::Refreshing ||
                                value.generation <= call.generation)
                                return {Code::stale};
                            auto route = select_catalogue_route(
                                {value.generation, call.endpoint, call.requires_vision});
                            if (route.code != HostCatalogCode::ok || !route.endpoint ||
                                *route.endpoint != call.endpoint)
                                return {Code::stale};
                            if (!call.phase.template dispatch<Event::Reopen>())
                                return {Code::invalid};
                            call.generation = value.generation;
                            call.budget = generation_call::BudgetGate{};
                            return {Code::ok, Action::admitted, value.id, call.endpoint};
                        } else {
                            if (call.busy())
                                return {Code::busy};
                            value.facts.limit =
                                1; // physical retries are already owned by ModelLogicalRetry
                            auto decision = retry::compile(value.facts);
                            auto endpoint = call.endpoint;
                            if (value.invocation_started && call.can_refresh() &&
                                decision.reason == retry::Reason::endpoint_spec_stale &&
                                !decision.provider_started) {
                                if (!call.phase.template dispatch<Event::Refresh>())
                                    return {Code::invalid};
                                return {Code::ok,        Action::refresh,
                                        value.id,        std::move(endpoint),
                                        decision.reason, false};
                            }
                            if (value.unaccounted_attempt && call.invoking()) {
                                if (value.unaccounted_attempt->endpoint != endpoint)
                                    return {Code::invalid};
                                auto attempt = usage_ledger_.apply(
                                    usage::FailedAttempt{std::move(*value.unaccounted_attempt)});
                                if (attempt.code != usage::Code::ok || !attempt.accepted)
                                    return {Code::accounting};
                            }
                            auto accounting = usage_ledger_.apply(usage::FailedRequest{endpoint});
                            if (accounting.code != usage::Code::ok || !accounting.accepted)
                                return {Code::accounting};
                            if (!complete_generation_call(value.id))
                                return {Code::invalid};
                            return {
                                Code::ok,        Action::failed,           {}, std::move(endpoint),
                                decision.reason, decision.provider_started};
                        }
                    }
                }
            },
            std::move(command));
    }
    usage::Reply apply_usage(usage::Command value) noexcept {
        return usage_ledger_.apply(std::move(value));
    }
    HostBindingPolicyReply binding_policy(HostBindingPolicyQuery value) noexcept {
        return registry_.describe_binding(std::move(value.image), std::move(value.query),
                                          std::move(value.expected_image));
    }
    HostEndpointPolicyInventory read_endpoint_policies(HostEndpointPolicyQuery value) noexcept {
        auto declarations = read_endpoint_declarations(value.inventory);
        return compile_endpoint_policies(
            std::move(declarations), std::move(value), bool(secrets_),
            [this](HostBindingPolicyQuery query) { return typed_binding_policy(std::move(query)); },
            [this](ColdImageArtifact shape, ColdImageArtifact strategy, BindingPolicyQuery facts) {
                return registry_.resolve_shape_strategy(
                    std::move(shape.path), std::move(shape.identity), std::move(strategy.path),
                    std::move(strategy.identity), std::move(facts));
            });
    }
    HostTypedBindingPolicyReply typed_binding_policy(HostBindingPolicyQuery value) noexcept {
        auto shape = value.query.shape;
        return validate_binding_descriptor(binding_policy(std::move(value)), std::move(shape));
    }
    HostCacheLifetimeReply cache_lifetime(HostCacheLifetimeQuery value) noexcept {
        return registry_.describe_cache(std::move(value.image), std::move(value.query));
    }
    anchor::Reply cache_anchor(anchor::Query query) {
        return streams_.write([query = std::move(query)](HostStreams& streams) mutable {
            return streams.anchors.select(std::move(query), anchor::now());
        });
    }
    reminder::Receipt cache_reminder(reminder::Command value) noexcept {
        return reminders_.apply(std::move(value));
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
            auto receipt = keepalive_account_.apply(std::move(value));
            if (receipt.code == keepalive::Code::ok) {
                paid_carrier_.reset();
                if (receipt.accepted && token)
                    paid_carrier_.emplace(
                        PaidCarrier{receipt.id, token, std::move(epoch), std::move(binding)});
            }
            return receipt;
        }
        if (action == keepalive::Action::settle && linked && !heartbeat_current({token}))
            value.accepted = false;
        auto started = value.started;
        auto elapsed = std::max(0., value.now - value.started);
        auto receipt = keepalive_account_.apply(std::move(value));
        if ((action == keepalive::Action::clear && receipt.code == keepalive::Code::ok) ||
            (action == keepalive::Action::consume && receipt.accepted))
            paid_carrier_.reset();
        if (action == keepalive::Action::settle && linked && receipt.accepted) {
            auto at = anchor::now();
            auto duration = static_cast<anchor::Tick>(
                std::min<double>(elapsed * 1000., static_cast<double>(at)));
            streams_.write([token, at = at - std::min(at, duration)](HostStreams& streams) {
                streams.anchors.renew(token, at);
            });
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
        return delays_.begin(value);
    }
    DelayTaken take_delay(HostNumber id) noexcept {
        return delays_.take(id);
    }
    PollStatus cancel_delay(HostNumber id) noexcept {
        return delays_.cancel(id);
    }
    void collect() {
        (void)registry_.collect_retired();
        pools_.write([](PoolIndex& index) {
            std::erase_if(index, [](auto const& item) { return item.second.value.expired(); });
        });
    }
    CloseResult configure_secrets(security::SecretStoreSetup input) {
        if (secrets_)
            return secret_setup_ && *secret_setup_ == input
                       ? CloseResult(Joined{})
                       : CloseResult(host_failure(FailureKind::invalid_request,
                                                  Extent::not_submitted,
                                                  "native secret store already configured"));
        if (registry_.bind("").status().code != RegistryCode::missing ||
            mounts_.read([](MountIndex const& value) { return !value.empty(); }))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native secret store must be configured before model publication");
        auto keys = security::SecretKeys::derive(input);
        if (auto* error = std::get_if<security::StoreFailure>(&keys))
            return host_failure(
                error->code == security::StoreCode::invalid ? FailureKind::invalid_request
                                                            : FailureKind::unavailable,
                Extent::not_submitted, "native secret store initialization refused");
        secrets_ = std::make_shared<security::HostSecretPort>(
            &loop_, input.root, std::move(std::get<security::SecretKeys>(keys)), capacity_);
        secret_setup_ = std::move(input);
        return Joined{};
    }
    MountReply mount(MountRequest request, std::optional<replay::CatalogBinding> catalog = {}) {
        if (!request.valid())
            return {{RegistryCode::invalid_identity}};
        auto const& spec = request.spec();
        if (spec.scope.empty() || spec.endpoint_id.empty() || spec.model_id.empty() ||
            spec.shape.empty())
            return {{RegistryCode::invalid_identity}};
        if (catalog && (!catalog_current(catalog, spec.endpoint_id)))
            return {{RegistryCode::bind_refused}};
        if (catalog) {
            auto committed = endpoint_configuration_.bound_mount(*catalog);
            if (committed && !request.matches(*committed))
                return {{RegistryCode::bind_refused}};
        }
        struct Known {
            bool same, full;
        };
        auto known = mounts_.read([&request, &catalog, this](MountIndex const& index) -> Known {
            auto found = index.find(request.endpoint());
            return {found != index.end() && request.matches(found->second.source) &&
                        same_mount_catalog(catalog, found->second.catalog),
                    found == index.end() && index.size() >= capacity_};
        });
        if (known.same)
            return {registry_.bind(spec.endpoint_id).status(), {}};
        if (known.full)
            return {{RegistryCode::capacity}};
        auto stamp = std::move(request).retain();
        auto const& input = stamp.spec();
        auto parsed = ir::parse_json(input.options);
        if (auto* error = std::get_if<ir::Error>(&parsed)) {
            (void)error;
            return {{RegistryCode::bind_refused}};
        }
        auto options = std::move(std::get<ir::Json>(parsed));
        if (catalog) {
            auto admitted = endpoint_configuration_.replay_policy(
                {catalog->endpoint, catalog->digest, catalog->generation, {}});
            if (admitted.code != HostCatalogCode::ok || !admitted.pin)
                return {{RegistryCode::bind_refused}};
            auto const& policy = admitted.pin->policy();
            if (policy.target.endpoint != input.endpoint_id ||
                policy.target.model != input.model_id || policy.target.shape != input.shape ||
                !bind_catalogue_replay(options, policy))
                return {{RegistryCode::bind_refused}};
        }
        struct PoolLookup {
            bool conflict;
            std::shared_ptr<HostHttp> value;
        };
        auto found = pools_.read([&input](PoolIndex const& index) -> PoolLookup {
            auto it = index.find(input.scope);
            if (it == index.end())
                return {false, {}};
            if (it->second.direct != input.direct || it->second.ca != input.ca)
                return {true, {}};
            return {false, it->second.value.lock()};
        });
        if (found.conflict)
            return {{RegistryCode::bind_refused}};
        auto transport = std::move(found.value);
        if (!transport) {
            if (pools_.read([](PoolIndex const& index) { return index.size(); }) >= capacity_)
                return {{RegistryCode::capacity}};
            auto initialized = http::Pool::create(
                loop_, capacity_,
                input.ca.empty() ? std::nullopt : std::optional<std::string>(input.ca),
                input.direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment,
                model_entry_socket());
            if (!initialized)
                return {{RegistryCode::bind_refused}, initialized.status};
            transport = std::make_shared<HostHttp>(std::move(initialized.pool));
            pools_.write([&](PoolIndex& index) {
                index.insert_or_assign(input.scope, PoolBinding{input.direct, input.ca, transport});
            });
        }
        // The immutable configuration pin is also the exact idempotency stamp.
        // Only a changed binding copies provider configuration into a generation.
        MountIndex prepared;
        prepared.emplace(input.endpoint_id, Mounted{stamp, std::move(catalog)});
        EndpointConfig config{input.endpoint_id, input.model_id, input.base_url,
                              {input.shape},     input.headers,  std::move(options)};
        auto socket = std::make_shared<HostWebSocket>(
            socket_pool_, input.direct ? http::ProxyPolicy::direct : http::ProxyPolicy::environment,
            input.ca.empty() ? std::nullopt : std::optional<std::string>(input.ca));
        auto status = registry_.publish_composed(
            std::filesystem::path(input.assembly_image), std::filesystem::path(input.image),
            std::filesystem::path(input.strategy_image), std::move(config),
            {std::move(transport), std::move(socket), storage_, secrets_});
        if (status) {
            invalidate_keepalive_endpoint(input.endpoint_id);
            streams_.write([endpoint = input.endpoint_id](HostStreams& streams) {
                streams.erase_anchor_endpoint(endpoint);
            });
            mounts_.write([&prepared](MountIndex& index) {
                index.erase(prepared.begin()->first);
                index.merge(prepared);
            });
        }
        return {status, {}};
    }
    RegistryStatus retire(std::string endpoint) {
        auto status = registry_.retire(endpoint);
        if (status) {
            invalidate_keepalive_endpoint(endpoint);
            streams_.write(
                [endpoint](HostStreams& streams) { streams.erase_anchor_endpoint(endpoint); });
            mounts_.write([&endpoint](MountIndex& index) { index.erase(endpoint); });
            lefts_.write([&endpoint](LeftTable& table) { table.erase_endpoint(endpoint); });
            budgets_.write([&endpoint](budget::Book& table) { table.erase_endpoint(endpoint); });
        }
        return status;
    }
    RegistryStatus retain(EndpointIds endpoints) {
        std::set<std::string, std::less<>> desired;
        for (auto& endpoint : endpoints.values)
            if (endpoint.empty() || !desired.insert(std::move(endpoint)).second)
                return {RegistryCode::invalid_identity};
        auto removed = mounts_.read([&desired](MountIndex const& index) {
            std::vector<std::string> result;
            for (auto const& [id, value] : index)
                if (!desired.contains(id))
                    result.push_back(id);
            return result;
        });
        for (auto& endpoint : removed) {
            auto status = retire(std::move(endpoint));
            if (!status)
                return status;
        }
        lefts_.write([&desired](LeftTable& table) { table.retain(desired); });
        budgets_.write([&desired](budget::Book& table) { table.retain(desired); });
        return {};
    }
    RegistryJoin shutdown() {
        if (paid_work_ || hot_claim_ || !delays_.empty() || !retries_.empty() ||
            !recovery_programs_.empty() || !compact_programs_.empty())
            return {{RegistryCode::bound_with_work}, false};
        abandon_keepalive();
        auto status = registry_.shutdown();
        if (status.joined && secrets_ && !secrets_->quiescent())
            return {{RegistryCode::bound_with_work}, false};
        if (status.status) {
            socket_pool_->shutdown();
            mounts_.write([](MountIndex& index) { index.clear(); });
            lefts_.write([](LeftTable& table) { table.clear(); });
            budgets_.write([](budget::Book& table) { table.clear(); });
            streams_.write([](HostStreams& streams) {
                streams.compacts.clear();
                streams.anchors.clear();
            });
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
        if (auto* error = std::get_if<ir::Error>(&parsed))
            return {error->kind == ir::ErrorKind::limit ? LeftCode::limit : LeftCode::syntax,
                    error->diagnostic};
        auto messages = replay::decode_message_slots(std::move(std::get<ir::Json>(parsed)),
                                                     std::move(input.message_slots));
        if (auto* error = std::get_if<ir::Error>(&messages))
            return {error->kind == ir::ErrorKind::limit ? LeftCode::limit : LeftCode::schema,
                    error->diagnostic};
        return lefts_.write(
            [base = std::move(input.base), change = input.change,
             segment = std::move(std::get<ir::MessageBatch>(messages))](LeftTable& table) mutable {
                return table.update(std::move(base), change, std::move(segment));
            });
    }
    LeftReceipt synchronize_left(LeftSync input) {
        auto admission = registry_.bind(input.base.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {LeftCode::stale, "native model registry not accepting left"};
        return lefts_.write([input = std::move(input)](LeftTable& table) mutable {
            return table.synchronize(std::move(input));
        });
    }
    budget::Reply measure_budget(budget::Input input) {
        return measure_request(std::move(input)).reply;
    }
    budget::SwitchAssessmentReply measure_switch_advice(budget::SwitchAssessment input,
                                                        ir::RequestRef retained_history = {},
                                                        ir::RequestRef retained_fixed = {}) {
        using namespace budget;
        auto unbound = [](BoundarySelection const& value) {
            auto* text = std::get_if<std::string>(&value);
            return text && text->empty();
        };
        if (input.history.key.endpoint != input.fixed.key.endpoint ||
            input.history.key.endpoint.empty() || !input.history.key.scope.empty() ||
            !input.fixed.key.scope.empty() || !unbound(input.history.boundary) ||
            !unbound(input.fixed.boundary))
            return {Code::invalid, "invalid switch advice measurement scope"};
        input.history.key.scope = "pal:control:model-switch:history";
        input.fixed.key.scope = "pal:control:model-switch:fixed";
        auto history =
            measure_request(std::move(input.history), false, std::move(retained_history)).reply;
        if (!history) {
            if (history.code != Code::effort_binding && history.code != Code::window_origin &&
                history.code != Code::opaque_binding && history.code != Code::history_feature)
                return {history.code, history.diagnostic, SwitchStage::history};
            input.facts.incompatible = true;
        }
        auto fixed =
            measure_request(std::move(input.fixed), false, std::move(retained_fixed)).reply;
        if (!fixed)
            return {fixed.code, fixed.diagnostic, SwitchStage::fixed};
        input.facts.fixed_tokens = fixed.estimate;
        return {Code::ok,
                {},
                SwitchStage::none,
                switch_advice(std::move(input.facts)),
                history.prepared_stable,
                fixed.prepared_stable};
    }
    budget::MeasuredRequest measure_request(budget::Input input, bool retain_usage = false,
                                            ir::RequestRef retained = {},
                                            bool retain_recovery = false) {
        std::optional<replay::CatalogBinding> catalogue;
        if (auto* guard = std::get_if<replay::GuardUse>(&input.replay_policy);
            guard && guard->pin.valid())
            catalogue = guard->pin.policy().catalog;
        if (!catalog_current(catalogue, input.key.endpoint))
            return {budget::Code::stale_catalog, "native endpoint catalogue generation changed"};
        auto admission = registry_.bind(input.key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {budget::Code::closed, "native model registry not accepting budget"};
        auto rules = retain_recovery && catalogue
                         ? endpoint_configuration_.recovery_rules(*catalogue)
                         : std::nullopt;
        auto result =
            budgets_.write([input = std::move(input), retain_usage, retained = std::move(retained),
                            retain_recovery, rules](budget::Book& book) mutable {
                return book.measure_request(std::move(input), retain_usage, std::move(retained),
                                            retain_recovery, rules);
            });
        if (result.reply)
            result.catalog = std::move(catalogue);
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
        auto rules = endpoint_configuration_.budget_rules(std::move(*binding));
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
        return budgets_.write([input = std::move(input)](budget::Book& book) mutable {
            return book.remember(std::move(input));
        });
    }

  private:
    budget::TerminalUsageReceipt remember_terminal_usage(budget::UsagePrefix prefix,
                                                         ir::ResponseRef terminal) {
        if (!prefix)
            return {};
        if (!terminal || !prefix->catalogue)
            return {{budget::Code::invalid, "missing native terminal usage authority"}};
        auto const& response = *terminal;
        auto const& usage = response.usage;
        auto reported = [&](std::string_view field, std::int64_t tokens) {
            return std::ranges::find(usage.reported_fields, field) != usage.reported_fields.end() ||
                   (usage.reported && usage.input_accounting == "unknown" &&
                    usage.reported_fields.empty() && tokens != 0);
        };
        if (response.provider_response_count != 1 || !usage.usage_anomaly.empty() ||
            (response.finish_reason != ir::Finish::stop &&
             response.finish_reason != ir::Finish::tool_calls &&
             response.finish_reason != ir::Finish::length) ||
            !reported("input_tokens", usage.input_tokens) ||
            !reported("output_tokens", usage.output_tokens))
            return {};
        if (usage.input_tokens < 0 || usage.output_tokens < 0)
            return {{budget::Code::limit, "native terminal usage outside token range"}};
        auto catalogue = *prefix->catalogue;
        if (!catalog_current(catalogue, prefix->key.endpoint))
            return {{budget::Code::stale_catalog, "native endpoint catalogue generation changed"}};
        auto tokens = static_cast<std::uint64_t>(usage.input_tokens) +
                      static_cast<std::uint64_t>(usage.output_tokens);
        auto result = remember_usage(
            {std::move(prefix),
             budget::BoundaryProfile{catalogue.generation, std::move(catalogue.digest)},
             {},
             tokens,
             std::move(terminal)});
        return {result, bool(result)};
    }

  public:
    budget::Reply remember_usage(budget::RememberUsage input) {
        if (!input.prefix)
            return {budget::Code::invalid, "missing measured usage prefix"};
        auto admission = registry_.bind(input.prefix->key.endpoint).status();
        if (!admission && admission.code != RegistryCode::missing)
            return {budget::Code::closed, "native model registry not accepting budget"};
        return budgets_.write([input = std::move(input)](budget::Book& book) mutable {
            return book.remember_usage(std::move(input));
        });
    }
    LeftReceipt forget_left(LeftAccess input) {
        return lefts_.write([input = std::move(input)](LeftTable& table) mutable {
            return table.forget(std::move(input));
        });
    }
    std::variant<ir::RequestRef, Failure>
    decode_projection(std::string encoded, std::optional<LeftAccess> left_access,
                      ir::MessageBatch right, ir::ToolBatch tools, ir::FrozenInput input,
                      std::vector<replay::MessageSlot> slots,
                      std::optional<ir::ResolvedPolicy> policy, ir::ActiveInput active = {}) {
        if (input && left_access)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "conflicting frozen prefixes");
        auto decoded =
            decode_host_request(std::move(encoded), std::move(right), std::move(tools),
                                std::move(input), std::move(slots), policy, std::move(active));
        return bind_left(std::move(decoded), std::move(left_access));
    }
    std::variant<ir::RequestRef, Failure> bind_left(std::variant<ir::RequestRef, Failure> decoded,
                                                    std::optional<LeftAccess> left_access) {
        if (auto* error = std::get_if<Failure>(&decoded))
            return std::move(*error);
        auto request = std::move(std::get<ir::RequestRef>(decoded));
        if (left_access && request->frozen_input)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "conflicting frozen prefixes");
        if (left_access) {
            if (request->logical_scope_id != left_access->key.scope)
                return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                    "native left scope mismatch");
            auto left =
                lefts_.read([left = std::move(*left_access), right = request->messages,
                             active = request->active_input](LeftTable const& table) mutable {
                    return table.resolve(std::move(left), std::move(right), std::move(active));
                });
            if (auto* failed = std::get_if<LeftReceipt>(&left)) {
                auto kind = failed->code == LeftCode::stale ? FailureKind::unavailable
                                                            : FailureKind::invalid_request;
                return host_failure(kind, Extent::not_submitted, std::string(failed->diagnostic));
            }
            auto split = *request;
            split.left = std::move(std::get<ir::FrozenLeftRef>(left));
            auto sealed = ir::NativeValues::seal_request(std::move(split));
            if (auto* error = std::get_if<ir::Error>(&sealed))
                return request_failure(*error);
            request = std::move(std::get<ir::RequestRef>(sealed));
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
        auto service =
            input.binding ? input.binding->service() : registry_.bind(std::move(input.endpoint));
        if (!service) {
            if (input.binding && !input.binding->finish_transform({}))
                host_invariant("native recovery transform admission lost authority");
            done(Observed(host_failure(FailureKind::closed, Extent::not_submitted,
                                       "native recovery binding is unavailable")));
            return;
        }
        auto operation = input.binding
                             ? service.continue_recovery_transform(std::move(input.command))
                             : service.recover_transform(std::move(input.command));
        invoke(std::move(operation), Extent::not_submitted,
               [done = std::move(done),
                binding = std::move(input.binding)](RecoveryResult value) mutable noexcept {
                   if (auto* error = std::get_if<Failure>(&value)) {
                       if (binding && !binding->finish_transform({}))
                           host_invariant("native recovery transform refusal lost authority");
                       done(Observed(std::move(*error)));
                   } else {
                       auto completed = std::move(std::get<Completed>(value));
                       if (binding && !binding->finish_transform(completed.response))
                           host_invariant("native recovery transform result lost authority");
                       done(Observed(HostObservation(std::move(completed))));
                   }
               });
    }
    static HostRecoveryBudgetOpening recovery_budget_opening(recovery::BudgetResult value) {
        return std::visit([](auto item) -> HostRecoveryBudgetOpening { return std::move(item); },
                          std::move(value));
    }
    template <class Done> void prepare_recovery_budget(HostRecoveryBudgetProbe input, Done done) {
        auto binding = std::move(input.binding);
        if (!binding || !input.timeout_ms ||
            !binding->belongs(recovery_owner_, binding->endpoint())) {
            done(HostRecoveryBudgetOpening(host_failure(FailureKind::invalid_request,
                                                        Extent::not_submitted,
                                                        "invalid native recovery budget binding")));
            return;
        }
        auto prepared = binding->prepare_budget(input.ticket, input.attempt, input.upper,
                                                std::move(input.previous));
        if (auto* failed = std::get_if<Failure>(&prepared)) {
            done(HostRecoveryBudgetOpening(std::move(*failed)));
            return;
        }
        auto ticket = input.ticket;
        if (!binding->budget_terms(ticket)) {
            done(recovery_budget_opening(binding->settle_budget(ticket)));
            return;
        }
        auto request = binding->budget_request(ticket);
        auto service = binding->service();
        auto number = streams_.write(
            [service, poll = input.poll, binding, ticket](HostStreams& streams) mutable {
                return streams.prepare(std::move(service), poll, {}, {}, {}, {}, {}, {}, {}, {}, {},
                                       RecoveryCountBinding{std::move(binding), ticket});
            });
        if (!number) {
            if (!binding->budget_failed(ticket, host_failure(FailureKind::unavailable,
                                                             Extent::not_submitted,
                                                             "native recovery count capacity")) ||
                !binding->budget_joined(ticket))
                host_invariant("native recovery count admission lost ticket");
            done(recovery_budget_opening(binding->settle_budget(ticket)));
            return;
        }
        bool split = request->has_prefix();
        auto operation =
            service.continue_recovery_count({std::move(request), AuxKind::count,
                                             CountMode::generation, 0, input.timeout_ms, split});
        invoke(std::move(operation), Extent::not_submitted,
               [this, number = *number, binding = std::move(binding), ticket,
                done = std::move(done)](AuxPrepareResult result) mutable noexcept {
                   if (auto* opened = std::get_if<StreamOpened>(&result)) {
                       streams_.write([number, lower = opened->id](HostStreams& streams) {
                           streams.publish(number, lower);
                       });
                       done(HostRecoveryBudgetOpening(HostOpened{
                           number, opened->wire_bytes, -1, {}, opened->compact_marker_count}));
                       return;
                   }
                   if (auto* counted = std::get_if<Counted>(&result)) {
                       if (!binding->budget_report(ticket, counted->input_tokens))
                           host_invariant("native recovery immediate count lost ticket");
                   } else if (auto* failed = std::get_if<Failure>(&result)) {
                       if (!binding->budget_failed(ticket, std::move(*failed)))
                           host_invariant("native recovery immediate refusal lost ticket");
                   } else {
                       if (!binding->budget_failed(
                               ticket, host_failure(FailureKind::protocol, Extent::unknown,
                                                    "unexpected recovery count evidence")))
                           host_invariant("native recovery count protocol lost ticket");
                   }
                   streams_.write([number](HostStreams& streams) { streams.refuse(number); });
                   done(recovery_budget_opening(binding->settle_budget(ticket)));
               });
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
        auto const& v = response->usage;
        usage::Facts facts{v.input_tokens,
                           v.uncached_input_tokens,
                           v.cached_input_tokens,
                           v.cache_write_input_tokens,
                           v.output_tokens,
                           v.reasoning_tokens,
                           v.reasoning_tokens_reported,
                           v.cost,
                           v.reported,
                           v.input_accounting == "unknown",
                           v.usage_anomaly,
                           v.reported_fields};
        auto result = usage_ledger_.finish_joined(
            std::string(binding->endpoint()), binding->catalogue_model(), std::move(facts),
            response->provider_response_count, std::move(attempts));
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
        auto started = start_recovery_program_impl(std::move(input), call);
        if (auto* error = std::get_if<Failure>(&started)) {
            error->extent = Extent::submitted;
            return std::move(*error);
        }
        return std::get<HostNumber>(started);
    }
    HostRecoveryProgramStarted start_recovery_program(HostRecoveryProgramStart input) {
        return start_recovery_program_impl(std::move(input), {});
    }

  private:
    HostRecoveryProgramStarted start_recovery_program_impl(HostRecoveryProgramStart input,
                                                           HostNumber call) {
        auto binding = std::move(input.binding);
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
            input.first.attempt_ids = {input.first.response->message.message_id};
        auto value = std::make_unique<RecoveryProgram>(std::move(binding), *policy,
                                                       std::move(input.first), input.discard, call);
        if (value->transaction.step().action == recovery::Action::aborted)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native recovery program policy");
        recovery_programs_.emplace(id, std::move(value));
        if (call.value)
            generation_calls_.find(call.value)->second.recovery = {id};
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
        done(std::move(failure));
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
                                  std::move(done));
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
                                      std::move(done));
                return;
            }
            program->busy = false;
            done(HostRecoveryProposed{{program->binding, next.ticket, next.attempt, next.upper,
                                       program->transaction.current_response()},
                                      std::move(receipt.instruction_id),
                                      std::move(program->transformed)});
            return;
        }
        defer([this, id, timeout, poll,
               done = std::make_unique<RecoveryDone>(std::move(done))]() mutable noexcept {
            drive_recovery_program(id, timeout, poll, std::move(*done));
        });
    }
    void drive_recovery_program(HostNumber id, std::uint32_t timeout, bool poll,
                                RecoveryDone done) {
        using recovery::Action;
        auto* program = recovery_program(id);
        auto step = program->transaction.step();
        if (step.action == Action::original || step.action == Action::complete) {
            if (auto failure = account_recovery_terminal(id)) {
                fail_recovery_program(id, std::move(*failure), std::move(done));
                return;
            }
            auto result = HostRecoveryFinished{std::move(program->transformed)};
            result.usage = remember_terminal_usage(program->binding->usage_prefix(),
                                                   program->transaction.current_response());
            recovery_programs_.erase(id.value);
            done(std::move(result));
            return;
        }
        if (step.action == Action::probe_escalation || step.action == Action::probe_continuation) {
            prepare_recovery_budget(
                {program->binding, step.ticket, step.attempt, step.upper,
                 program->transaction.current_response(), timeout, poll},
                [this, id, timeout, poll,
                 done = std::move(done)](HostRecoveryBudgetOpening result) mutable {
                    if (auto* failure = std::get_if<Failure>(&result)) {
                        fail_recovery_program(id, std::move(*failure), std::move(done));
                    } else if (auto* opened = std::get_if<HostOpened>(&result)) {
                        auto* program = recovery_program(id);
                        program->busy = false;
                        done(std::move(*opened));
                    } else
                        publish_recovery_budget(
                            id, timeout, poll, std::move(std::get<recovery::BudgetReceipt>(result)),
                            std::move(done));
                });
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
                                  std::move(done));
            return;
        }
        auto command = program->transaction.transform(step.ticket);
        if (!command) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "native recovery transform omitted command"),
                                  std::move(done));
            return;
        }
        recover_transform(
            {std::string(program->binding->endpoint()), std::move(*command), program->binding},
            [this, id, timeout, poll, step, sanitize,
             done = std::move(done)](Observed result) mutable {
                auto observation = std::move(result).raw();
                if (auto* failure = std::get_if<Failure>(&observation.value)) {
                    fail_recovery_program(id, std::move(*failure), std::move(done));
                    return;
                }
                auto* completed = std::get_if<Completed>(&observation.value);
                if (!completed || !completed->response) {
                    fail_recovery_program(
                        id,
                        host_failure(FailureKind::protocol, Extent::not_submitted,
                                     "native recovery transform omitted response"),
                        std::move(done));
                    return;
                }
                auto* program = recovery_program(id);
                RecoveryFragment fragment{completed->response, completed->response->attempt_ids};
                auto next = sanitize
                                ? program->transaction.sanitized(step.ticket, std::move(fragment))
                                : program->transaction.merged(step.ticket, std::move(fragment));
                if (next.action == Action::invalid) {
                    fail_recovery_program(id,
                                          host_failure(FailureKind::invalid_request,
                                                       Extent::not_submitted,
                                                       "native recovery transform receipt refused"),
                                          std::move(done));
                    return;
                }
                if (!sanitize) {
                    if (auto failure = account_recovery_terminal(id)) {
                        fail_recovery_program(id, std::move(*failure), std::move(done));
                        return;
                    }
                    auto event = step.action == Action::merge_success     ? 1
                                 : step.action == Action::merge_exhausted ? 2
                                                                          : 0;
                    auto finished = HostRecoveryFinished{
                        std::move(*completed), static_cast<std::uint8_t>(event),
                        program->transaction.escalated() && step.attempt == 0, step.attempt,
                        step.upper};
                    finished.usage = remember_terminal_usage(
                        program->binding->usage_prefix(), program->transaction.current_response());
                    recovery_programs_.erase(id.value);
                    done(std::move(finished));
                    return;
                }
                program->transformed = std::move(*completed);
                defer([this, id, timeout, poll,
                       done = std::make_unique<RecoveryDone>(std::move(done))]() mutable noexcept {
                    drive_recovery_program(id, timeout, poll, std::move(*done));
                });
            });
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
                                  std::move(done));
            return;
        }
        if (program->binding->pending_probe(step.ticket)) {
            if (input.submitted) {
                fail_recovery_program(id,
                                      host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "unexpected native recovery count receipt"),
                                      std::move(done));
                return;
            }
            auto result = finish_recovery_budget({program->binding, step.ticket, false});
            if (auto* failure = std::get_if<Failure>(&result))
                fail_recovery_program(id, std::move(*failure), std::move(done));
            else
                publish_recovery_budget(id, input.timeout_ms, input.poll,
                                        std::move(std::get<recovery::BudgetReceipt>(result)),
                                        std::move(done));
            return;
        }
        if (step.action == recovery::Action::submit_escalation ||
            step.action == recovery::Action::submit_continuation) {
            if (input.submitted && input.submitted->response && program->generation_call.value)
                input.submitted->attempt_ids = {input.submitted->response->message.message_id};
            if (!input.submitted ||
                !program->binding->settled_generation(step.ticket, input.submitted->response) ||
                program->transaction.accepted(step.ticket, std::move(*input.submitted)).action ==
                    recovery::Action::invalid) {
                fail_recovery_program(id,
                                      host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "native recovery submission receipt refused"),
                                      std::move(done));
                return;
            }
        } else if (input.submitted) {
            fail_recovery_program(id,
                                  host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                               "unexpected native recovery submission receipt"),
                                  std::move(done));
            return;
        }
        drive_recovery_program(id, input.timeout_ms, input.poll, std::move(done));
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
        auto prepared = std::move(std::get<recovery::Candidate>(candidate));
        RecoveryProjectionFacts facts{
            0,
            static_cast<std::uint64_t>(prepared.request->messages->size()),
            registry_.bind(std::string(binding->endpoint())).same_generation(binding->service()),
            {}};
        if (prepared.request->left)
            facts.left = prepared.request->left->read([](ir::FrozenLeftData const& data) {
                return static_cast<std::uint64_t>(data.message_count);
            });
        if ((prepared.request->frozen_input &&
             !budget::add(facts.right, prepared.request->frozen_input->count)) ||
            (prepared.request->active_input &&
             !budget::add(facts.right, prepared.request->active_input->count))) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native recovery projection count overflow")));
            return;
        }
        if (facts.left && facts.active_generation) {
            if (auto access = binding->original_left()) {
                auto current = lefts_.read([access = *access, right = prepared.request->messages,
                                            active = prepared.request->active_input](
                                               LeftTable const& table) mutable {
                    return table.resolve(std::move(access), std::move(right), std::move(active));
                });
                if (auto* left = std::get_if<ir::FrozenLeftRef>(&current);
                    left && *left == prepared.request->left)
                    facts.left_access = std::move(access);
            }
        }
        HostGenerate command{{std::string(binding->endpoint()), {}, input.timeout_ms},
                             std::move(input.response_id),
                             input.stream};
        command.poll = input.poll;
        command.cache_scope = std::move(input.cache_scope);
        command.context = std::move(input.context);
        command.recovery.continuation = std::move(input.permit);
        generate(
            std::move(command),
            [done = std::move(done),
             facts = std::move(facts)](HostGenerateResult result) mutable noexcept {
                if (auto* opened = std::get_if<HostOpened>(&result))
                    opened->recovery_projection = std::move(facts);
                done(std::move(result));
            },
            std::move(prepared.request));
    }
    template <class Done>
    void generate_retained_with_call(HostGenerate input, Done done, ir::RequestRef right,
                                     std::optional<std::uint64_t> reminder_estimate = {},
                                     std::string human_turn = {},
                                     std::optional<budget::PaidHotCompact> hot = {}) {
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
        generate(
            std::move(input),
            [this, call, done = std::move(done)](HostGenerateResult result) mutable {
                if (call.value)
                    settle_generation_opening(call, result);
                done(std::move(result));
            },
            std::move(right), reminder_estimate, std::move(human_turn), std::move(hot));
    }
    template <class Done>
    void generate(HostGenerate input, Done done, ir::RequestRef retained = {},
                  std::optional<std::uint64_t> reminder_estimate = {}, std::string human_turn = {},
                  std::optional<budget::PaidHotCompact> hot = {}) {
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
            human.emplace(HumanUsageEvidence{std::move(*identity)});
            if (reminder_estimate && input.context.purpose == GenerationPurpose::conversation &&
                retained->logical_scope_id == "pal:resident" && input.catalog) {
                if (auto source = endpoint_configuration_.reminder_source(*input.catalog)) {
                    if (source->cache_turn_plan && !human_turn.empty()) {
                        human->capture_requested = source->paid_carrier_capture;
                        human->cache_turn = human_turn;
                        input.cache_scope = HostCacheScope{human_turn, std::move(human_turn),
                                                           human->capture_requested};
                    }
                    human->reminder = reminder::Capture{std::move(*source), input.response_id,
                                                        *reminder_estimate, reminder::clock_now()};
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
            human->cache_turn = turn;
            human->compact_retirement = RetireCacheTurn{turn};
            input.cache_scope =
                HostCacheScope{turn, std::move(turn), true, HostNumber{hot->key.carrier}};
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
            auto mounted = mount(std::move(*input.mount), input.catalog);
            if (!mounted.status || !mounted.pool) {
                done(HostGenerateResult(std::move(mounted)));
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
                                    : registry_.bind(std::move(input.input.endpoint));
        if (!service) {
            done(HostGenerateResult(host_failure(FailureKind::closed)));
            return;
        }
        auto recovery_left = input.recovery.capture ? input.left : std::nullopt;
        auto capture_left = continuation ? continuation->binding->original_left() : input.left;
        auto decoded =
            retained
                ? bind_left(std::move(retained), std::move(input.left))
                : decode_projection(
                      std::move(input.input.request), std::move(input.left),
                      std::move(input.input.right_batch), std::move(input.input.frozen_tools),
                      std::move(input.input.frozen_input), std::move(input.input.message_slots),
                      input.input.resolved_policy, std::move(input.input.active_input));
        if (auto* error = std::get_if<Failure>(&decoded)) {
            done(HostGenerateResult(std::move(*error)));
            return;
        }
        auto request = std::move(std::get<ir::RequestRef>(decoded));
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
            auto value = std::move(std::get<ir::Json>(parsed));
            if (!value.is_object()) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request)));
                return;
            }
            expected.emplace(std::move(value));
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
                                  std::move(*input.cache_scope->anchor_context)});
            if (!registry_.bind(endpoint).same_generation(service))
                anchor_candidate->context.transient = true;
        }
        std::optional<GenerationCacheScope> scope;
        if (input.cache_scope && (!input.cache_scope->anchor_context ||
                                  input.cache_scope->anchor_context->provider_scope))
            scope.emplace(GenerationCacheScope{std::move(input.cache_scope->turn),
                                               std::move(input.cache_scope->frontier_turn),
                                               input.cache_scope->keepalive_requested});
        Generate command{std::move(request),      std::move(input.response_id), input.stream,
                         input.input.timeout_ms,  std::move(expected),          std::move(scope),
                         std::move(input.context)};
        const bool ordinary_human = human &&
                                    command.context.purpose == GenerationPurpose::conversation &&
                                    command.request->logical_scope_id == "pal:resident";
        if (claim) {
            open_generation(std::move(service), std::move(endpoint), std::move(command), input.poll,
                            true, std::move(done), claim, input.retry, input.recovery.capture,
                            std::move(continuation), std::move(input.recovery_budget),
                            std::move(recovery_left), std::move(capture_left),
                            std::move(anchor_candidate), std::move(human), std::move(hot));
            return;
        }
        if (capture || ordinary_human) {
            if (ordinary_human &&
                keepalive_account({keepalive::Action::clear}).code != keepalive::Code::ok) {
                done(
                    HostGenerateResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "native ordinary cache retirement refused")));
                return;
            }
            auto previous = keepalive_.write([](KeepaliveState& value) {
                value.latest_capture = {};
                auto old = std::move(value.slot);
                value.slot.reset();
                return old;
            });
            if (previous) {
                auto operation = previous->service.drop_keepalive({std::move(previous->ticket)});
                auto resume =
                    [this, service, endpoint = std::move(endpoint), command = std::move(command),
                     poll = input.poll, done = std::move(done), options = input.retry,
                     retain_recovery = input.recovery.capture,
                     continuation = std::move(continuation),
                     recovery_seed = std::move(input.recovery_budget),
                     recovery_left = std::move(recovery_left),
                     capture_left = std::move(capture_left),
                     anchor_candidate = std::move(anchor_candidate), human = std::move(human),
                     capture](CloseResult result) mutable noexcept {
                        if (auto* error = std::get_if<Failure>(&result))
                            done(HostGenerateResult(std::move(*error)));
                        else
                            open_generation(std::move(service), std::move(endpoint),
                                            std::move(command), poll, capture, std::move(done), {},
                                            options, retain_recovery, std::move(continuation),
                                            std::move(recovery_seed), std::move(recovery_left),
                                            std::move(capture_left), std::move(anchor_candidate),
                                            std::move(human));
                    };
                // The large detached opening belongs to this one cold continuation,
                // not every inline invocation slot.
                invoke(std::move(operation), Extent::not_submitted,
                       [task = std::make_unique<decltype(resume)>(std::move(resume))](
                           CloseResult result) mutable noexcept { (*task)(std::move(result)); });
                return;
            }
        }
        open_generation(std::move(service), std::move(endpoint), std::move(command), input.poll,
                        capture, std::move(done), {}, input.retry, input.recovery.capture,
                        std::move(continuation), std::move(input.recovery_budget),
                        std::move(recovery_left), std::move(capture_left),
                        std::move(anchor_candidate), std::move(human));
    }
    template <class Done>
    void open_generation(BoundService service, std::string endpoint, Generate command, bool poll,
                         bool capture, Done done, std::optional<HostNumber> claim = {},
                         RetryOptions options = {}, bool retain_recovery = false,
                         std::optional<RecoveryPermit> continuation = {},
                         std::optional<budget::RecoverySeed> recovery_seed = {},
                         std::optional<LeftAccess> recovery_left = {},
                         std::optional<LeftAccess> capture_left = {},
                         std::optional<anchor::Candidate> anchor_candidate = {},
                         std::optional<HumanUsageEvidence> human = {},
                         std::optional<budget::PaidHotCompact> hot = {}) {
        if (continuation &&
            !continuation->binding->can_start(continuation->ticket, continuation->previous)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native recovery permit is not current")));
            return;
        }
        if (capture && (!registry_.bind(endpoint).same_generation(service) ||
                        (command.cache_scope && cache_turn_closed(command.cache_scope->turn)))) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native generation binding retired")));
            return;
        }
        auto claimed =
            claim
                ? keepalive_.read([&](KeepaliveState const& value) -> std::optional<KeepaliveSlot> {
                      if (!value.slot || value.slot->token.value != claim->value ||
                          value.slot->endpoint != endpoint ||
                          !value.slot->service.same_generation(service))
                          return {};
                      return value.slot;
                  })
                : std::nullopt;
        if (claim && (!claimed || !left_current(claimed->left))) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native compact token retired")));
            return;
        }
        if (hot && (!claim || claim->value != hot->key.carrier || !paid_carrier_ ||
                    !paid_carrier_->source ||
                    check_hot_compact(*hot, paid_carrier_->source->catalog) !=
                        budget::PaidHotCompactCheck::ok)) {
            done(HostGenerateResult(
                host_failure(FailureKind::closed, Extent::not_submitted,
                             "native paid compact carrier changed before opening")));
            return;
        }
        if (claim && anchor_candidate) {
            if (!paid_carrier_ || paid_carrier_->token != claim->value) {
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
            human && !human->cache_turn.empty() &&
                    command.context.purpose == GenerationPurpose::conversation
                ? HostCacheOwnership::dialogue_turn
                : HostCacheOwnership::none;
        auto number = streams_.write(
            [service, poll,
             turn = command.cache_scope ? command.cache_scope->turn
                    : anchor_candidate  ? anchor_candidate->turn
                                        : std::string{},
             capture_endpoint = capture ? endpoint : std::string{},
             recovery_endpoint = retain_recovery ? std::move(endpoint) : std::string{},
             origin = retain_recovery ? std::optional<Generate>(command) : std::nullopt,
             continuation,
             recovery_seed = retain_recovery ? std::move(recovery_seed) : std::nullopt,
             recovery_left = retain_recovery ? std::move(recovery_left) : std::nullopt,
             capture_left = capture ? std::move(capture_left) : std::nullopt,
             anchor_candidate = std::move(anchor_candidate),
             human = std::move(human)](HostStreams& streams) mutable {
                return streams.prepare(
                    std::move(service), poll, {}, {}, std::move(turn), std::move(capture_endpoint),
                    {}, std::move(recovery_endpoint), std::move(origin), std::move(continuation),
                    std::move(recovery_seed), {}, std::move(recovery_left), std::move(capture_left),
                    std::move(anchor_candidate), {}, std::move(human));
            });
        if (!number) {
            done(HostGenerateResult(host_failure(FailureKind::unavailable)));
            return;
        }
        if (hot) {
            auto const& key = hot->key;
            auto admitted =
                keepalive_account_.apply({keepalive::Action::claim, key.account, key.anchor.epoch,
                                          key.anchor.binding, reminder::clock_now()});
            if (!admitted.accepted || admitted.id != key.account) {
                streams_.write(
                    [number = *number](HostStreams& streams) { streams.refuse(number); });
                done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                     "native paid compact claim refused")));
                return;
            }
            hot_claim_.emplace(HotCompactClaim{std::move(*hot), *number});
        }
        if (continuation && !continuation->binding->begin(continuation->ticket,
                                                          continuation->previous, command.request))
            host_invariant("native recovery opening lost its exact permit");
        if (capture)
            keepalive_.write([number, claim](KeepaliveState& value) {
                value.latest_capture = *number;
                if (claim)
                    value.slot.reset();
            });
        if (claimed)
            command.cache_scope->compact_claim = claimed->ticket;
        if (options.limit > 1) {
            if (!retries_.try_emplace(number->value, service, command, options).second)
                host_invariant("logical retry stream reused");
        }
        auto operation = continuation ? service.continue_generation(std::move(command))
                                      : service.generate(std::move(command));
        invoke(
            std::move(operation), Extent::not_submitted,
            [this, number = *number, claimed = std::move(claimed), cache_ownership,
             done = std::move(done)](GenerateResult result) mutable noexcept {
                if (auto* opened = std::get_if<StreamOpened>(&result)) {
                    if (auto* slot = retry_slot(number))
                        slot->attempt.opened(opened->id);
                    streams_.write([number, lower = opened->id,
                                    &evidence = opened->evidence](HostStreams& streams) {
                        streams.publish(number, lower);
                        streams.anchor_prepared(number, evidence);
                    });
                    HostOpened receipt{number, opened->wire_bytes, -1, std::move(opened->evidence)};
                    receipt.cache_ownership = cache_ownership;
                    done(HostGenerateResult(std::move(receipt)));
                } else {
                    auto error = std::move(std::get<Failure>(result));
                    if (auto* slot = retry_slot(number)) {
                        auto decision = slot->attempt.reject(error);
                        if (decision.retry) {
                            slot->pending = std::make_unique<AttemptNotice>(AttemptRejected{
                                slot->attempt.response_id(), slot->attempt.index(),
                                decision.delay_ms, static_cast<std::uint8_t>(decision.reason),
                                std::move(error)});
                            streams_.write([number](HostStreams& streams) {
                                streams.publish(number, {0}, true);
                            });
                            done(HostGenerateResult(HostOpened{number, 0, -1, {}, {}, true}));
                            return;
                        }
                        slot->attempt.retire(true);
                        retries_.erase(number.value);
                    }
                    streams_.write([number](HostStreams& streams) { streams.refuse(number); });
                    if (claimed) {
                        auto drop = claimed->service.drop_keepalive({std::move(claimed->ticket)});
                        invoke(
                            std::move(drop), Extent::not_submitted,
                            [this, number, error = std::move(error),
                             done = std::move(done)](CloseResult released) mutable noexcept {
                                if (hot_claim_ && hot_claim_->stream.value == number.value) {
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
                                done(HostGenerateResult(std::move(error)));
                            });
                        return;
                    }
                    done(HostGenerateResult(std::move(error)));
                }
            });
    }
    CompactStarted begin_compact(CompactStart input) {
        if (input.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter opaque program");
        if (!catalog_current(input.seed.catalog, input.seed.endpoint))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "stale compact catalogue generation");
        return streams_.write([input = std::move(input)](HostStreams& streams) mutable {
            return streams.compacts.begin(std::move(input));
        });
    }
    compact::Step control_compact(compact::Control input) {
        return streams_.write(
            [input](HostStreams& streams) { return streams.compacts.control(input); });
    }
    compact::CatalogueCompleted finalize_catalogue_compact(HostNumber input) {
        compact::AttemptId id{input.value};
        auto catalogue = streams_.read(
            [id](HostStreams const& streams) { return streams.compacts.catalogue(id); });
        const bool current = catalogue && catalog_current(catalogue, catalogue->endpoint);
        return streams_.write([id, current](HostStreams& streams) {
            return streams.compacts.complete_catalogue(id, current);
        });
    }
    compact::ReplayCompleted complete_compact_replay(compact::CompleteReplay input) {
        auto catalogue = streams_.read([id = input.attempt](HostStreams const& streams) {
            return streams.compacts.catalogue(id);
        });
        if (catalogue)
            input.same_adapter = catalog_current(catalogue, catalogue->endpoint);
        return streams_.write(
            [input](HostStreams& streams) { return streams.compacts.complete_replay(input); });
    }
    compact::FailureDisposition finish_compact(compact::Finish input) {
        auto found = compact_programs_.find(input.attempt.value);
        if (found != compact_programs_.end() && found->second->busy)
            return compact::FailureDisposition::invalid;
        auto result = streams_.write(
            [input](HostStreams& streams) { return streams.compacts.finish(input); });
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
            auto wire = project_measured_input(seed.right, std::move(projection));
            if (auto* failure = std::get_if<Failure>(&wire)) {
                done(HostBudgetOpening(std::move(*failure)));
                return;
            }
            successor.emplace(std::move(std::get<ir::RequestRef>(wire)));
            if (!streams_.read([attempt, &successor](HostStreams const& streams) {
                    return streams.compacts.verifies_successor(attempt, *successor);
                })) {
                done(HostBudgetOpening(host_failure(FailureKind::invalid_request,
                                                    Extent::not_submitted,
                                                    "compact successor lost its owned replay")));
                return;
            }
        }
        auto prepared = streams_.write([attempt, stage, &seed](HostStreams& streams) {
            return streams.compacts.prepare(attempt, stage, seed);
        });
        if (auto* value = std::get_if<compact::CountReceipt>(&prepared)) {
            done(HostBudgetOpening(*value));
            return;
        }
        if (auto* failure = std::get_if<Failure>(&prepared)) {
            done(HostBudgetOpening(std::move(*failure)));
            return;
        }
        auto wire = successor
                        ? std::variant<ir::RequestRef, Failure>(std::move(*successor))
                        : project_measured_input(std::move(seed.right), std::move(projection));
        if (auto* failure = std::get_if<Failure>(&wire)) {
            done(HostBudgetOpening(std::move(*failure)));
            return;
        }
        auto terms = std::get<compact::CountTerms>(prepared);
        prepare_scored_count(std::move(input), terms, std::move(std::get<ir::RequestRef>(wire)),
                             std::move(done));
    }
    template <class Done>
    void prepare_catalogue_successor(CatalogueSuccessorOpening input, Done done) {
        auto context = streams_.read([id = input.attempt](HostStreams const& streams) {
            return streams.compacts.successor_context(id);
        });
        if (!context) {
            done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                   Extent::not_submitted,
                                                   "missing native compact successor context")));
            return;
        }
        auto& [retained, limits] = *context;
        retained.guard.check_route = retained.guard.check_payload = true;
        limits.verify = false;
        prepare_owned_successor({input.attempt, std::move(input.mount), std::move(retained.scope),
                                 std::move(retained.boundary), std::move(retained.guard), limits,
                                 input.timeout_ms, input.poll},
                                std::move(done), true);
    }
    template <class Done>
    void prepare_owned_successor(OwnedSuccessorOpening input, Done done,
                                 bool retained_context = false) {
        if (!retained_context && streams_.read([id = input.attempt](HostStreams const& streams) {
                return bool(streams.compacts.catalogue(id));
            })) {
            done(OwnedSuccessorResult(
                host_failure(FailureKind::invalid_request, Extent::not_submitted,
                             "catalogue compact requires retained successor context")));
            return;
        }
        auto built = streams_.read([&input](HostStreams const& streams) {
            return streams.compacts.successor(input.attempt, input.mount.endpoint(),
                                              input.mount.model());
        });
        if (auto* failure = std::get_if<Failure>(&built)) {
            done(OwnedSuccessorResult(std::move(*failure)));
            return;
        }
        auto candidate = std::get<compact::Attempts::SuccessorCandidate>(std::move(built));
        auto request = candidate.request();
        budget::Input context{{input.mount.spec().endpoint_id, std::move(input.scope)},
                              std::move(input.boundary),
                              "[]",
                              {},
                              {},
                              std::move(input.guard)};
        context.frozen_input = request->frozen_input;
        context.active_input = request->active_input;
        context.frozen_tools = request->tools;
        auto measured = measure_request(std::move(context), false, request);
        if (!measured.reply) {
            done(OwnedSuccessorResult(measured.reply));
            return;
        }
        if (!streams_.read(
                [id = input.attempt, catalogue = measured.catalog](HostStreams const& streams) {
                    return streams.compacts.catalogue_matches(id, catalogue);
                })) {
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
        budget::plan_budget(
            measured.reply, std::get<budget::Limits>(bound),
            [this, &input, &request, &candidate, &done](budget::Planned plan) noexcept {
                if (!plan.measured || plan.policy.count != budget::CountAction::local) {
                    done(OwnedSuccessorResult(budget::Reply{
                        budget::Code::invalid, "invalid native successor budget plan"}));
                    return;
                }
                auto reserved =
                    streams_.write([&candidate, target = plan.policy.target](HostStreams& streams) {
                        return streams.compacts.reserve_successor(std::move(candidate), target);
                    });
                if (auto* refusal = std::get_if<Failure>(&reserved)) {
                    done(OwnedSuccessorResult(std::move(*refusal)));
                    return;
                }
                HostAux args{{input.mount.spec().endpoint_id, {}, input.timeout_ms},
                             AuxKind::count,
                             CountMode::generation,
                             0,
                             std::move(input.mount),
                             input.poll,
                             {}};
                prepare_scored_count(
                    std::move(args), std::get<compact::CountTerms>(reserved), std::move(request),
                    [done = std::move(done)](HostBudgetOpening result) mutable noexcept {
                        std::visit(
                            [&done](auto& item) {
                                using T = std::decay_t<decltype(item)>;
                                if constexpr (std::is_same_v<T, budget::CountSettlement> ||
                                              std::is_same_v<T, budget::SourceTier>)
                                    done(OwnedSuccessorResult(
                                        host_failure(FailureKind::protocol, Extent::unknown,
                                                     "invalid native successor receipt")));
                                else
                                    done(OwnedSuccessorResult(std::move(item)));
                            },
                            result);
                    });
            });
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
                               std::optional<HumanUsageEvidence> accounting = {},
                               std::string debug_id = {}) {
        if (operation != compact::OwnedOp::submit) {
            prepare_aux(std::move(input), std::move(done), {}, std::move(retained), {},
                        OwnedDescription{attempt, operation, std::move(seed)});
            return;
        }
        auto step = streams_.write([attempt, &seed](HostStreams& streams) {
            return streams.compacts.reserve_submission(attempt, seed);
        });
        if (step.action != compact::Action::submit) {
            done(HostAuxResult(step));
            return;
        }
        input.target = step.target;
        // Native opaque submission binds a detached projection with no extra left.
        // Only the physical submit credit (never description or counting) logs.
        if (debug_id.empty()) {
            prepare_aux(std::move(input), std::move(done), {}, std::move(retained), attempt, {},
                        std::move(accounting));
            return;
        }
        auto debug = human_debug::request(retained, debug_id);
        prepare_aux(
            std::move(input),
            [debug, debug_id = std::move(debug_id),
             done = std::move(done)](HostAuxResult value) mutable noexcept {
                if (auto* opened = std::get_if<HostOpened>(&value))
                    opened->debug_failure = debug;
                else if (!debug_id.empty()) {
                    auto* failure = std::get_if<Failure>(&value);
                    human_debug::opaque_outcome(OpaqueDebugOutcome::refused,
                                                failure ? failure->extent : Extent::not_submitted,
                                                std::move(debug_id));
                }
                done(std::move(value));
            },
            {}, std::move(retained), attempt, {}, std::move(accounting));
    }
    using CompactDescriptionDone = std::function<void(HostAuxResult)>;
    template <class Done>
    void describe_compact_input(GenerateOpening opening, compact::AttemptId attempt,
                                compact::OwnedOp operation, Done done, bool account_human = false,
                                std::string debug_id = {}) {
        if (opening.seed.hot_compact || !opening.seed.right ||
            opening.seed.endpoint != opening.mount.endpoint() || !opening.timeout_ms ||
            !catalog_current(opening.seed.catalog, opening.seed.endpoint) ||
            !valid_measured_prefix(opening.projection, opening.left, opening.seed.active_input)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "invalid retained compact description binding"));
            return;
        }
        auto projected = project_measured_input(opening.seed.right, std::move(opening.projection));
        if (auto* failure = std::get_if<Failure>(&projected)) {
            done(std::move(*failure));
            return;
        }
        HostAux args{{opening.seed.endpoint, {}, opening.timeout_ms},
                     operation == compact::OwnedOp::submit ? AuxKind::compact
                                                           : AuxKind::describe_compact,
                     CountMode::generation,
                     0,
                     std::move(opening.mount),
                     operation == compact::OwnedOp::submit && opening.poll,
                     std::move(opening.left),
                     opening.seed.catalog};
        std::optional<HumanUsageEvidence> accounting;
        if (account_human) {
            auto identity =
                opening.seed.catalog ? human_identity(*opening.seed.catalog) : std::nullopt;
            if (operation != compact::OwnedOp::submit || !identity ||
                !valid_semantic_compact_tools(opening.seed.right->tools,
                                              opening.seed.right->policy.tool_choice) ||
                opening.seed.right->policy.tool_choice != "none") {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "invalid human compact accounting binding"));
                return;
            }
            accounting.emplace(HumanUsageEvidence{std::move(*identity)});
        }
        prepare_owned_compact(std::move(args), attempt, operation, std::move(opening.seed),
                              std::move(std::get<ir::RequestRef>(projected)), std::move(done),
                              std::move(accounting), std::move(debug_id));
    }
    void describe_owned_compact_pair(OwnedCompactPair input, CompactDescriptionDone done) {
        auto id = input.attempt;
        auto pending =
            input.pending ? std::make_unique<GenerateOpening>(std::move(*input.pending)) : nullptr;
        // Each underlying callback uses the existing admission state machine;
        // the interpreter never receives an intermediate description decision.
        describe_compact_input(
            std::move(input.source), id, compact::OwnedOp::describe_source,
            [this, id, pending = std::move(pending),
             done = std::move(done)](HostAuxResult result) mutable noexcept {
                auto* step = std::get_if<compact::Step>(&result);
                if (!step || step->action !=
                                 (pending ? compact::Action::describe : compact::Action::submit)) {
                    if (step && step->action != compact::Action::refused)
                        done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                          "native compact description sequence changed"));
                    else
                        done(std::move(result));
                    return;
                }
                if (!pending) {
                    done(std::move(result));
                    return;
                }
                describe_compact_input(std::move(*pending), id, compact::OwnedOp::describe_pending,
                                       std::move(done));
            });
    }
    bool compact_program_owned(compact::AttemptId id) const noexcept {
        return compact_programs_.contains(id.value) ||
               streams_.read(
                   [id](HostStreams const& streams) { return streams.compacts.native_owned(id); });
    }
    compact::ProgramEffect compact_effect(compact::AttemptId id) const noexcept {
        return streams_.read(
            [id](HostStreams const& streams) { return streams.compacts.program_effect(id); });
    }
    void compact_yield(compact::AttemptId id, CompactProgramResult result, CompactDone done) {
        auto found = compact_programs_.find(id.value);
        if (found != compact_programs_.end())
            found->second->busy = false;
        done(std::move(result));
    }
    void compact_continue(compact::AttemptId id, CompactDone done) {
        defer([this, id, done = std::make_unique<CompactDone>(std::move(done))]() mutable noexcept {
            drive_compact_program(id, false, std::move(*done));
        });
    }
    template <class Result>
    void compact_count_result(compact::AttemptId id, Result value, CompactDone done) {
        if (auto* count = std::get_if<compact::CountReceipt>(&value)) {
            if (count->step.action == compact::Action::refused)
                compact_yield(id, count->step, std::move(done));
            else
                compact_continue(id, std::move(done));
            return;
        }
        std::visit(
            [&](auto& item) {
                using T = std::decay_t<decltype(item)>;
                if constexpr (std::is_same_v<T, HostOpened> || std::is_same_v<T, Failure> ||
                              std::is_same_v<T, MountReply> || std::is_same_v<T, budget::Reply>)
                    compact_yield(id, std::move(item), std::move(done));
                else
                    compact_yield(id,
                                  host_failure(FailureKind::protocol, Extent::unknown,
                                               "unexpected compact program count receipt"),
                                  std::move(done));
            },
            value);
    }
    void drive_compact_program(compact::AttemptId id, bool submit, CompactDone done,
                               std::string debug_id = {}) {
        using E = compact::ProgramEffect;
        auto found = compact_programs_.find(id.value);
        if (found == compact_programs_.end()) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "unknown native compact program"));
            return;
        }
        auto& program = *found->second;
        if (program.source.seed.opaque_prefix) {
            auto const& seed = program.source.seed;
            auto route = seed.catalog ? compact_route(*seed.catalog) : std::nullopt;
            auto selected = seed.catalog
                                ? select_catalogue_route({seed.catalog->generation, {}, false})
                                : HostCatalogueRouteReceipt{HostCatalogCode::invalid};
            if (!route || route->mode != HostCompactMode::opaque_window ||
                selected.code != HostCatalogCode::ok ||
                selected.endpoint != std::optional<std::string>(seed.endpoint)) {
                compact_yield(id,
                              host_failure(FailureKind::invalid_request, Extent::unknown,
                                           "native opaque compact binding changed"),
                              std::move(done));
                return;
            }
        }
        auto effect = compact_effect(id);
        if (submit && effect != E::submit) {
            compact_yield(id,
                          host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                       "unexpected compact submission credit"),
                          std::move(done));
            return;
        }
        if (effect == E::pending && !program.pending) {
            compact_yield(id, CompactNeedPending{}, std::move(done));
            return;
        }
        if (effect == E::source || effect == E::pending) {
            auto opening = effect == E::source ? program.source : *program.pending;
            auto stage =
                effect == E::source ? compact::CountStage::source : compact::CountStage::pending;
            if (!catalog_current(opening.seed.catalog, opening.seed.endpoint) ||
                !opening.seed.right || opening.mount.endpoint() != opening.seed.endpoint ||
                !valid_measured_prefix(opening.projection, opening.left,
                                       opening.seed.active_input)) {
                compact_yield(id,
                              host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                           "invalid retained compact count binding"),
                              std::move(done));
                return;
            }
            HostAux args{{opening.seed.endpoint, {}, opening.timeout_ms},
                         AuxKind::count,
                         effect == E::source ? CountMode::compact_source : CountMode::generation,
                         0,
                         std::move(opening.mount),
                         program.poll,
                         std::move(opening.left),
                         opening.seed.catalog};
            prepare_compact_count(
                std::move(args), id, stage, std::move(opening.seed), std::move(opening.projection),
                [this, id, done = std::move(done)](HostBudgetOpening value) mutable noexcept {
                    compact_count_result(id, std::move(value), std::move(done));
                });
            return;
        }
        if (effect == E::describe) {
            describe_owned_compact_pair(
                {program.source, program.pending, id},
                [this, id, done = std::move(done)](HostAuxResult value) mutable noexcept {
                    if (auto* step = std::get_if<compact::Step>(&value);
                        step && step->action == compact::Action::submit) {
                        compact_continue(id, std::move(done));
                        return;
                    }
                    std::visit(
                        [&](auto& item) {
                            using T = std::decay_t<decltype(item)>;
                            if constexpr (std::is_same_v<T, Failure> ||
                                          std::is_same_v<T, MountReply> ||
                                          std::is_same_v<T, compact::Step>)
                                compact_yield(id, std::move(item), std::move(done));
                            else
                                compact_yield(
                                    id,
                                    host_failure(FailureKind::protocol, Extent::not_submitted,
                                                 "unexpected compact description receipt"),
                                    std::move(done));
                        },
                        value);
                });
            return;
        }
        if (effect == E::submit) {
            if (!submit) {
                compact_yield(id, CompactSubmitReady{}, std::move(done));
                return;
            }
            auto opening = program.source;
            opening.timeout_ms = program.timeout_ms;
            opening.poll = program.poll;
            describe_compact_input(
                std::move(opening), id, compact::OwnedOp::submit,
                [this, id, done = std::move(done)](HostAuxResult value) mutable noexcept {
                    std::visit(
                        [&](auto& item) {
                            using T = std::decay_t<decltype(item)>;
                            if constexpr (std::is_same_v<T, HostOpened> ||
                                          std::is_same_v<T, Failure> ||
                                          std::is_same_v<T, MountReply> ||
                                          std::is_same_v<T, compact::Step>)
                                compact_yield(id, std::move(item), std::move(done));
                            else
                                compact_yield(id,
                                              host_failure(FailureKind::protocol, Extent::unknown,
                                                           "unexpected compact submission receipt"),
                                              std::move(done));
                        },
                        value);
                },
                program.account_human, std::move(debug_id));
            return;
        }
        if (effect == E::successor) {
            auto const& opening = program.pending ? *program.pending : program.source;
            prepare_catalogue_successor(
                {id, opening.mount, opening.timeout_ms, program.poll},
                [this, id, done = std::move(done)](OwnedSuccessorResult value) mutable noexcept {
                    compact_count_result(id, std::move(value), std::move(done));
                });
            return;
        }
        if (effect == E::binding) {
            auto value = finalize_catalogue_compact({id.value});
            if (auto* result = std::get_if<compact::CatalogueResult>(&value)) {
                compact_programs_.erase(id.value);
                done(std::move(*result));
            } else if (auto* failure = std::get_if<Failure>(&value))
                compact_yield(id, std::move(*failure), std::move(done));
            else
                compact_yield(id, std::get<compact::Step>(value), std::move(done));
            return;
        }
        compact_yield(id,
                      host_failure(FailureKind::invalid_request, Extent::unknown,
                                   "native compact program physical effect not joined or refused"),
                      std::move(done));
    }
    void advance_compact_program(CompactProgramAdvance input, CompactDone done,
                                 bool native_bound = false, bool account_human = false,
                                 std::string debug_id = {}) {
        auto id = input.attempt;
        auto found = compact_programs_.find(id.value);
        if (input.start) {
            if (found != compact_programs_.end() || !input.measured || input.submit ||
                !input.timeout_ms || native_bound != bool(input.measured->seed.opaque_prefix) ||
                compact_effect(id) != compact::ProgramEffect::source) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "invalid native compact program start"));
                return;
            }
            found = compact_programs_
                        .emplace(id.value, std::make_unique<CompactProgram>(
                                               CompactProgram{std::move(*input.measured),
                                                              {},
                                                              input.timeout_ms,
                                                              input.poll,
                                                              false,
                                                              account_human}))
                        .first;
        } else if (found == compact_programs_.end() || found->second->busy ||
                   input.poll != found->second->poll ||
                   native_bound != bool(found->second->source.seed.opaque_prefix)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "invalid native compact program credit"));
            return;
        } else if (input.measured) {
            if (input.submit || found->second->pending ||
                compact_effect(id) != compact::ProgramEffect::pending) {
                done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                  "unexpected compact pending input"));
                return;
            }
            found->second->pending = std::move(input.measured);
        }
        found->second->busy = true;
        drive_compact_program(id, input.submit, std::move(done), std::move(debug_id));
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
            advance_compact_program({id, {}, 0, false, input.submit, false}, std::move(done), true,
                                    false, std::move(input.debug_submission_id));
            return;
        }
        auto opening = std::move(*input.start);
        auto& seed = opening.seed;
        auto const& layout = opening.projection;
        if (!id.value || input.submit || !seed.catalog || seed.semantic_prefix ||
            !seed.opaque_prefix || !seed.opaque_successor || !seed.right || seed.active_input ||
            seed.endpoint != seed.catalog->endpoint || layout.detached != seed.opaque_prefix ||
            layout.active || layout.active_input || layout.skip || !layout.leading.empty() ||
            !layout.preamble.empty() || !opening.timeout_ms || opening.poll ||
            !valid_semantic_compact_tools(seed.right->tools, seed.right->policy.tool_choice) ||
            seed.right->policy.tool_choice != "none") {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "native opaque compact source binding changed"));
            return;
        }
        if (!streams_.read([id, &seed](HostStreams const& streams) {
                return streams.compacts.matches_native_source(id, seed);
            })) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "opaque compact attempt does not own measured source"));
            return;
        }
        auto mount = bound_mount(*seed.catalog);
        auto route = compact_route(*seed.catalog);
        auto selected = select_catalogue_route({seed.catalog->generation, {}, false});
        if (!mount || !route || route->mode != HostCompactMode::opaque_window ||
            selected.code != HostCatalogCode::ok ||
            selected.endpoint != std::optional<std::string>(seed.endpoint)) {
            done(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                              "native opaque compact route unavailable"));
            return;
        }
        auto timeout = opening.timeout_ms;
        GenerateOpening measured{std::move(seed),
                                 std::move(opening.projection),
                                 MountRequest(std::move(*mount)),
                                 {},
                                 timeout,
                                 false};
        advance_compact_program({id, std::move(measured), timeout, true, false, false},
                                std::move(done), true,
                                input.accounting == GenerationAccounting::human);
    }
    template <class Done>
    void prepare_retained_scored_count(HostAux input, HostCountPolicy terms,
                                       ir::RequestRef retained, ir::RequestRef original,
                                       Done done) {
        auto call = input.generation_count_call;
        if (call.value &&
            (!input.catalog ||
             !admit_generation_call(call, input.input.endpoint, input.catalog->generation) ||
             !generation_calls_.find(call.value)->second.budget.claim_count(std::move(original)))) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native generation count admission changed")));
            return;
        }
        prepare_scored_count(
            std::move(input), terms, std::move(retained),
            [this, call, done = std::move(done)](HostBudgetOpening result) mutable {
                settle_generation_count_opening(call, result);
                done(std::move(result));
            });
    }
    template <class Done>
    void prepare_scored_count(HostAux input, HostCountPolicy terms, ir::RequestRef retained,
                              Done done) {
        prepare_aux(
            std::move(input),
            [this, terms, done = std::move(done)](HostAuxResult value) mutable noexcept {
                if (auto* count = std::get_if<Counted>(&value)) {
                    auto receipt =
                        streams_.write([terms, tokens = count->input_tokens](HostStreams& streams) {
                            return streams.settle_count<HostBudgetOpening>(terms, tokens,
                                                                           Extent::not_submitted);
                        });
                    done(std::move(receipt));
                } else if (auto* stream = std::get_if<HostOpened>(&value))
                    done(HostBudgetOpening(*stream));
                else if (auto* failure = std::get_if<Failure>(&value))
                    done(HostStreams::settle_failed_count<HostBudgetOpening>(terms,
                                                                             std::move(*failure)));
                else if (auto* mount = std::get_if<MountReply>(&value))
                    done(HostBudgetOpening(std::move(*mount)));
                else
                    host_invariant("budget count returned unexpected evidence");
            },
            terms, std::move(retained));
    }
    template <class Done>
    void prepare_aux(HostAux input, Done done, std::optional<HostCountPolicy> terms = {},
                     ir::RequestRef retained = {},
                     std::optional<compact::AttemptId> submission = {},
                     std::optional<OwnedDescription> description = {},
                     std::optional<HumanUsageEvidence> accounting = {}) {
        if (input.mount) {
            if (input.mount->endpoint() != input.input.endpoint) {
                done(HostAuxResult(host_failure(FailureKind::invalid_request)));
                return;
            }
            auto mounted = mount(std::move(*input.mount), input.catalog);
            if (!mounted.status || !mounted.pool) {
                done(HostAuxResult(std::move(mounted)));
                return;
            }
        }
        if (input.left && input.left->key.endpoint != input.input.endpoint) {
            done(HostAuxResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                            "native left endpoint mismatch")));
            return;
        }
        auto service = registry_.bind(std::move(input.input.endpoint));
        if (!service) {
            done(HostAuxResult(host_failure(FailureKind::closed)));
            return;
        }
        bool split = bool(input.left) || bool(input.input.frozen_input) ||
                     bool(input.input.active_input) || (retained && retained->has_prefix());
        auto decoded =
            retained
                ? bind_left(std::move(retained), std::move(input.left))
                : decode_projection(
                      std::move(input.input.request), std::move(input.left),
                      std::move(input.input.right_batch), std::move(input.input.frozen_tools),
                      std::move(input.input.frozen_input), std::move(input.input.message_slots),
                      input.input.resolved_policy, std::move(input.input.active_input));
        if (auto* error = std::get_if<Failure>(&decoded)) {
            done(HostAuxResult(std::move(*error)));
            return;
        }
        if (input.kind == AuxKind::describe_compact) {
            auto projected = std::move(std::get<ir::RequestRef>(decoded));
            auto retained = description ? projected : ir::RequestRef{};
            auto op = service.prepare_aux({std::move(projected), input.kind, input.mode,
                                           input.target, input.input.timeout_ms, split});
            invoke(std::move(op), Extent::not_submitted,
                   [this, done = std::move(done), description = std::move(description),
                    retained = std::move(retained)](AuxPrepareResult result) mutable noexcept {
                       if (auto* evidence = std::get_if<CompactionEvidence>(&result)) {
                           if (description) {
                               auto decision = streams_.write(
                                   [&description, &retained, evidence](HostStreams& streams) {
                                       return streams.compacts.authorize(
                                           description->attempt, description->operation,
                                           description->seed, std::move(retained), *evidence);
                                   });
                               if (decision.retained ||
                                   (decision.step.action != compact::Action::submit &&
                                    decision.step.action != compact::Action::describe)) {
                                   done(HostAuxResult(decision.step));
                                   return;
                               }
                           }
                           done(HostAuxResult(std::move(*evidence)));
                       } else if (auto* failure = std::get_if<Failure>(&result))
                           done(HostAuxResult(std::move(*failure)));
                       else
                           host_invariant("compact evidence unexpectedly opened stream");
                   });
            return;
        }
        auto number = streams_.write(
            [service, poll = input.poll, terms, submission, count = input.generation_count_call,
             accounting = std::move(accounting)](HostStreams& streams) mutable {
                return streams.prepare(std::move(service), poll, terms, submission, {}, {}, {}, {},
                                       {}, {}, {}, {}, {}, {}, {}, count, std::move(accounting));
            });
        if (!number) {
            done(HostAuxResult(host_failure(FailureKind::unavailable)));
            return;
        }
        auto operation =
            service.prepare_aux({std::move(std::get<ir::RequestRef>(decoded)), input.kind,
                                 input.mode, input.target, input.input.timeout_ms, split});
        invoke(std::move(operation), Extent::not_submitted,
               [this, number = *number,
                done = std::move(done)](AuxPrepareResult result) mutable noexcept {
                   if (auto* opened = std::get_if<StreamOpened>(&result)) {
                       streams_.write([number, lower = opened->id](HostStreams& streams) {
                           streams.publish(number, lower);
                       });
                       done(HostAuxResult(HostOpened{
                           number, opened->wire_bytes, -1, {}, opened->compact_marker_count}));
                   } else {
                       streams_.write([number](HostStreams& streams) { streams.refuse(number); });
                       if (auto* counted = std::get_if<Counted>(&result))
                           done(HostAuxResult(*counted));
                       else if (auto* failure = std::get_if<Failure>(&result))
                           done(HostAuxResult(std::move(*failure)));
                       else
                           host_invariant(
                               "auxiliary stream unexpectedly returned compact evidence");
                   }
               });
    }
    template <class Done> void finish_joined(HostNumber number, Observed joined, Done done) {
        auto waiter = drain_waiter_.write([number](auto& slot) -> std::optional<DrainWaiter> {
            if (!slot || slot->number.value != number.value)
                return {};
            auto result = std::move(slot);
            slot.reset();
            return result;
        });
        done(std::move(joined));
        if (waiter)
            defer(std::move(waiter->resume));
    }
    template <class Done> void finish_observation(HostNumber number, Observation value, Done done) {
        auto joined =
            streams_.write([number, value = std::move(value)](HostStreams& streams) mutable {
                return streams.pull_joined(number, std::move(value));
            });
        finish_joined(number, std::move(joined), std::move(done));
    }
    void finish_retry_notice(HostNumber number, std::unique_ptr<AttemptNotice> notice,
                             RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry notice lost stream");
        auto lower = slot->attempt.lower().value_or(StreamId{0});
        auto joined = streams_.write(
            [number, lower, notice = std::move(notice)](HostStreams& streams) mutable {
                return streams.retry_joined(number, lower, std::move(notice));
            });
        finish_joined(number, std::move(joined), std::move(done));
    }
    void retry_open(HostNumber number, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry open lost stream");
        auto command = slot->attempt.opening();
        if (!command) {
            finish_observation(number,
                               host_failure(FailureKind::closed, Extent::not_submitted,
                                            "native retry opening refused"),
                               std::move(done));
            return;
        }
        invoke(std::move(*command), Extent::not_submitted,
               [this, number, done = std::move(done)](GenerateResult result) mutable noexcept {
                   auto* slot = retry_slot(number);
                   if (!slot)
                       host_invariant("native retry open join lost stream");
                   auto& attempt = slot->attempt;
                   if (auto* opened = std::get_if<StreamOpened>(&result)) {
                       attempt.opened(opened->id);
                       if (attempt.cancelled()) {
                           streams_.write([number, lower = opened->id](HostStreams& streams) {
                               streams.replace_lower(number, lower);
                           });
                           attempt.complete();
                           finish_observation(number, Cancelled{}, std::move(done));
                           return;
                       }
                       finish_retry_notice(number,
                                           std::make_unique<AttemptNotice>(AttemptOpened{
                                               attempt.response_id(), attempt.index(),
                                               opened->wire_bytes, std::move(opened->evidence)}),
                                           std::move(done));
                   } else {
                       auto error = std::move(std::get<Failure>(result));
                       auto decision = attempt.reject(error);
                       // Even exhausted re-open refusals carry the exact new attempt ID.
                       // A zero delay declares a terminal refusal, never another send.
                       finish_retry_notice(
                           number,
                           std::make_unique<AttemptNotice>(AttemptRejected{
                               attempt.response_id(), attempt.index(), decision.delay_ms,
                               static_cast<std::uint8_t>(decision.reason), std::move(error)}),
                           std::move(done));
                   }
               });
    }
    void retry_delay(HostNumber number, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot || !slot->attempt.begin_delay())
            host_invariant("native retry delay admission invariant");
        auto delay = slot->attempt.delay_ms();
        auto opened = delays_.begin(
            {delay}, [this, number, done](HostNumber receipt, DelayTaken result) mutable noexcept {
                auto* current = retry_slot(number);
                if (!current || (current->timer.value && current->timer.value != receipt.value))
                    host_invariant("native retry timer receipt mismatch");
                current->timer = {};
                bool elapsed = result.status && result.outcome == DelayOutcome::elapsed;
                auto turn = streams_.read(
                    [number](HostStreams const& streams) { return streams.cache_turn(number); });
                if (cache_turn_closed(turn))
                    current->attempt.request_cancel();
                if (current->attempt.delay_joined(elapsed)) {
                    retry_open(number, std::move(done));
                } else if (current->attempt.cancelled() ||
                           result.outcome == DelayOutcome::cancelled) {
                    finish_observation(number, Cancelled{}, std::move(done));
                } else {
                    finish_observation(number,
                                       host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                    "native retry timer join failed; system=" +
                                                        std::to_string(result.system)),
                                       std::move(done));
                }
            });
        if (!opened.status) {
            if (slot->attempt.delay_joined(false))
                host_invariant("native retry delay refused but advanced");
            finish_observation(number,
                               host_failure(FailureKind::unavailable, Extent::not_submitted,
                                            "native retry timer admission failed; system=" +
                                                std::to_string(opened.status.system)),
                               std::move(done));
        } else if (slot->attempt.state() == retry::Attempt::State::Waiting)
            slot->timer = opened.id;
    }
    void retry_next(HostNumber number, bool presentation, RetryDone done) {
        auto* slot = retry_slot(number);
        if (!slot)
            host_invariant("native retry lost logical stream");
        using State = retry::Attempt::State;
        auto& attempt = slot->attempt;
        if (slot->pending) {
            finish_retry_notice(number, std::move(slot->pending), std::move(done));
            return;
        }
        if (attempt.cancelled() && attempt.state() == State::Terminal) {
            finish_observation(number, Cancelled{}, std::move(done));
            return;
        }
        if (attempt.state() == State::Ready) {
            retry_delay(number, std::move(done));
            return;
        }
        if (attempt.state() != State::Active || !attempt.lower()) {
            finish_observation(number,
                               host_failure(FailureKind::closed, Extent::unknown,
                                            "native logical retry is not active"),
                               std::move(done));
            return;
        }
        auto operation = attempt.service().next({*attempt.lower()});
        invoke(std::move(operation), Extent::unknown,
               [this, number, presentation,
                done = std::move(done)](Observation value) mutable noexcept {
                   auto* slot = retry_slot(number);
                   if (!slot)
                       host_invariant("native retry pull join lost stream");
                   auto& attempt = slot->attempt;
                   attempt.observe(value);
                   if (auto* failure = std::get_if<Failure>(&value)) {
                       auto decision = attempt.reject(*failure);
                       if (!decision.retry) {
                           finish_observation(number, std::move(value), std::move(done));
                           return;
                       }
                       // No new lower request until the exact rejected carrier physically joins.
                       auto close = attempt.service().close(
                           {*attempt.lower(), GenerationDisposition::discard, false});
                       invoke(std::move(close), Extent::unknown,
                              [this, number, failure = std::move(*failure), decision,
                               done = std::move(done)](CloseResult result) mutable noexcept {
                                  auto* current = retry_slot(number);
                                  if (!current)
                                      host_invariant("native rejected retry lost stream");
                                  auto& attempt = current->attempt;
                                  auto* error = std::get_if<Failure>(&result);
                                  attempt.rejected_joined(!error);
                                  if (error) {
                                      error->extent = Extent::unknown;
                                      finish_observation(number, std::move(*error),
                                                         std::move(done));
                                      return;
                                  }
                                  if (attempt.cancelled()) {
                                      streams_.write([number](HostStreams& streams) {
                                          streams.replace_lower(number, {0});
                                      });
                                      finish_observation(number, Cancelled{}, std::move(done));
                                      return;
                                  }
                                  finish_retry_notice(
                                      number,
                                      std::make_unique<AttemptNotice>(AttemptRejected{
                                          attempt.response_id(), attempt.index(), decision.delay_ms,
                                          static_cast<std::uint8_t>(decision.reason),
                                          std::move(failure)}),
                                      std::move(done));
                              });
                       return;
                   }
                   if (std::holds_alternative<Completed>(value) ||
                       std::holds_alternative<Cancelled>(value))
                       attempt.complete();
                   if (auto* activity = std::get_if<Activity>(&value);
                       presentation && activity && !activity->http_status &&
                       activity->headers.empty() && activity->evidence.empty() &&
                       !activity->wire_send && !activity->first_socket_frame) {
                       defer([this, number, done = std::move(done)]() mutable noexcept {
                           retry_next(number, true, std::move(done));
                       });
                       return;
                   }
                   finish_observation(number, std::move(value), std::move(done));
               });
    }
    template <class Done> void next_observed(HostNumber number, Done done, bool poll = false) {
        auto found = streams_.write(
            [number, poll](HostStreams& streams) { return streams.begin_pull(number, poll); });
        if (auto* failure = std::get_if<Failure>(&found)) {
            done(HostObservation(std::move(*failure)));
            return;
        }
        auto entry = std::move(std::get<HostStreamAccess>(found));
        if (auto refusal = authorize_hot_pull(number)) {
            finish_observation(number, std::move(*refusal), std::move(done));
            return;
        }
        if (entry.heartbeat_token.value) {
            if (!heartbeat_current(entry.heartbeat_token)) {
                finish_observation(number,
                                   host_failure(FailureKind::closed, Extent::not_submitted,
                                                "native keepalive token retired"),
                                   std::move(done));
                return;
            }
            streams_.write([number](HostStreams& streams) { streams.authorize_heartbeat(number); });
        }
        if (retry_slot(number)) {
            retry_next(number, false, std::move(done));
            return;
        }
        invoke(entry.service.next({entry.lower}), Extent::unknown,
               [this, number, done = std::move(done)](Observation value) mutable noexcept {
                   finish_observation(number, std::move(value), std::move(done));
               });
    }
    // One public presentation credit may consume several lower observations.
    // The generated host remains Pulling and retains the exact generation
    // throughout. Only a head, semantic value or terminal joins the credit.
    void presentation_step(HostNumber number, HostStreamAccess entry,
                           AsyncObservation::Producer producer) noexcept {
        auto operation = entry.service.next({entry.lower});
        invoke(std::move(operation), Extent::unknown,
               [this, number, producer](Observation value) mutable noexcept {
                   if (auto* activity = std::get_if<Activity>(&value);
                       activity && !activity->http_status && activity->headers.empty() &&
                       activity->evidence.empty() && !activity->wire_send &&
                       !activity->first_socket_frame) {
                       // A new FF task avoids reentrant module calls and lets cancellation
                       // or drain run between heartbeat observations. The candidate task
                       // carries the same ticket; on rejection the original completion
                       // port joins the credit with an explicit failure.
                       auto resume = [this, number, producer]() mutable noexcept {
                           auto access = streams_.read([number](HostStreams const& streams)
                                                           -> std::optional<HostStreamAccess> {
                               return streams.pulling(number) ? streams.lookup(number)
                                                              : std::nullopt;
                           });
                           if (!access)
                               host_invariant("native presentation lost its pending stream");
                           presentation_step(number, std::move(*access), producer);
                       };
                       static_assert(sizeof(decltype(resume)) <= Task::sbo_size &&
                                         alignof(decltype(resume)) <= Task::align,
                                     "presentation heartbeat continuation must remain inline");
                       Task continuation{std::move(resume)};
                       if (ff_.try_dispatch_batch(&continuation, 1) == 1)
                           return;
                       value = host_failure(FailureKind::unavailable, Extent::unknown,
                                            "native presentation continuation refused");
                   }
                   finish_observation(number, std::move(value),
                                      [producer](Observed joined) mutable noexcept {
                                          producer.complete(std::move(joined));
                                      });
               });
    }
    void next_presentation(HostNumber number, AsyncObservation::Producer producer) noexcept {
        auto found = streams_.write(
            [number](HostStreams& streams) { return streams.begin_pull(number, true); });
        if (auto* failure = std::get_if<Failure>(&found)) {
            producer.complete(HostObservation(std::move(*failure)));
            return;
        }
        auto entry = std::move(std::get<HostStreamAccess>(found));
        if (auto refusal = authorize_hot_pull(number)) {
            finish_observation(number, std::move(*refusal),
                               [producer](Observed joined) mutable noexcept {
                                   producer.complete(std::move(joined));
                               });
            return;
        }
        if (entry.heartbeat_token.value) {
            if (!heartbeat_current(entry.heartbeat_token)) {
                finish_observation(number,
                                   host_failure(FailureKind::closed, Extent::not_submitted,
                                                "native keepalive token retired"),
                                   [producer](Observed joined) mutable noexcept {
                                       producer.complete(std::move(joined));
                                   });
                return;
            }
            streams_.write([number](HostStreams& streams) { streams.authorize_heartbeat(number); });
        }
        if (retry_slot(number)) {
            retry_next(number, true, [producer](Observed joined) mutable noexcept {
                producer.complete(std::move(joined));
            });
            return;
        }
        presentation_step(number, std::move(entry), producer);
    }
    template <class Done> void cancel(HostNumber number, Done done) {
        auto entry =
            streams_.read([number](HostStreams const& streams) { return streams.lookup(number); });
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
        invoke(entry->service.cancel({entry->lower}), Extent::unknown, std::move(done));
    }
    template <class Done>
    void close(HostNumber number, Done done,
               GenerationDisposition disposition = GenerationDisposition::discard,
               bool retain_carrier = true) {
        auto entry =
            streams_.write([number](HostStreams& streams) { return streams.begin_close(number); });
        if (!entry) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::unknown)));
            return;
        }
        if (auto* slot = retry_slot(number); slot && !slot->attempt.lower()) {
            if (disposition == GenerationDisposition::accept) {
                streams_.write([number](HostStreams& streams) { streams.close_failed(number); });
                done(CloseResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                              "native retry has no accepted carrier")));
                return;
            }
            slot->attempt.request_cancel();
            slot->attempt.retire(true);
            retries_.erase(number.value);
            join_generation_effect(
                streams_.write([number](HostStreams& streams) { return streams.join(number); }),
                number);
            done(CloseResult(Joined{}));
            return;
        }
        auto endpoint = disposition == GenerationDisposition::accept
                            ? streams_.read([number](HostStreams const& streams) {
                                  return streams.capture_endpoint(number);
                              })
                            : std::string{};
        bool authorize = retain_carrier && !endpoint.empty() &&
                         registry_.bind(endpoint).same_generation(entry->service) &&
                         keepalive_.read([number](KeepaliveState const& value) {
                             return value.latest_capture.value == number.value;
                         });
        auto capture_left = authorize ? streams_.read([number](HostStreams const& streams) {
            return streams.capture_left(number);
        })
                                      : std::nullopt;
        auto service = entry->service;
        // Stateless shape streams physically join on terminal presentation.
        // Acceptance of host-local cache source evidence is not shape-level
        // carrier acceptance; the latter is reserved for real provider scope.
        auto host_only = streams_.read(
            [number](HostStreams const& streams) { return streams.host_anchor_only(number); });
        auto operation =
            service.close({entry->lower, host_only ? GenerationDisposition::discard : disposition,
                           authorize && !host_only});
        invoke(
            std::move(operation), Extent::unknown,
            [this, number, endpoint = std::move(endpoint), service = std::move(service), authorize,
             capture_left = std::move(capture_left), disposition,
             done = std::move(done)](CloseResult result) mutable noexcept {
                if (auto* joined = std::get_if<Joined>(&result)) {
                    if (auto* slot = retry_slot(number)) {
                        slot->attempt.retire(true);
                        retries_.erase(number.value);
                    }
                    join_generation_effect(streams_.write([number,
                                                           disposition](HostStreams& streams) {
                        return streams.join(number, disposition == GenerationDisposition::accept);
                    }),
                                           number);
                    if (!retire_hot_claim(number)) {
                        done(CloseResult(
                            host_failure(FailureKind::unavailable, Extent::not_submitted,
                                         "native paid compact claim retirement unconfirmed")));
                        return;
                    }
                    if (joined->carrier) {
                        auto left = joined->carrier_requires_current_left ? std::move(capture_left)
                                                                          : std::nullopt;
                        bool current = authorize &&
                                       registry_.bind(endpoint).same_generation(service) &&
                                       left_current(left) &&
                                       keepalive_.read([number](KeepaliveState const& value) {
                                           return value.latest_capture.value == number.value;
                                       });
                        if (current) {
                            keepalive_.write([&](KeepaliveState& value) {
                                value.slot.emplace(KeepaliveSlot{number, std::move(endpoint),
                                                                 service, *joined->carrier,
                                                                 std::move(left)});
                            });
                            joined->keepalive_token = number.value;
                        } else {
                            // A retired offer cannot escape as host authority.
                            if (joined->anthropic)
                                joined->anthropic->keepalive_available = false;
                            auto drop = service.drop_keepalive({std::move(*joined->carrier)});
                            joined->carrier.reset();
                            invoke(
                                std::move(drop), Extent::not_submitted,
                                [result = std::move(result),
                                 done = std::move(done)](CloseResult released) mutable noexcept {
                                    if (std::holds_alternative<Failure>(released))
                                        std::fputs(
                                            "native model host: stale keepalive carrier release refused\n",
                                            stderr);
                                    done(std::move(result));
                                });
                            return;
                        }
                    }
                } else
                    streams_.write(
                        [number](HostStreams& streams) { streams.close_failed(number); });
                done(std::move(result));
            });
    }
    std::optional<usage::Identity> human_identity(replay::CatalogBinding binding) const {
        if (!usage_ledger_.configured())
            return {};
        return endpoint_configuration_.usage_identity(std::move(binding));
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
            eligible ? std::optional<PaidSource>(PaidSource{value.source.catalog, std::move(turn)})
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
        auto recorded = reminders_.apply(reminder::successful(
            std::move(value), lifetime.value, now, std::move(*timestamp), reported, input));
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
                                          std::move(epoch),
                                          std::move(binding),
                                          now,
                                          planned,
                                          terms,
                                          *paid,
                                          false,
                                          std::move(provider),
                                          {},
                                          token});
        if (receipt.code != keepalive::Code::ok)
            std::fputs("native paid cache capture refused\n", stderr);
        if (receipt.accepted && !receipt.release_carrier && paid_carrier_ &&
            paid_carrier_->account == receipt.id && paid_carrier_->token == token) {
            paid_carrier_->source = std::move(source);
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
            const bool reported = evidence->facts && reminder::input_reported(*evidence->facts);
            const auto input =
                reported
                    ? static_cast<std::uint64_t>(std::max<std::int64_t>(0, evidence->facts->input))
                    : 0;
            receipt.accounting =
                evidence->invalid ? usage::Reply{usage::Code::invalid}
                                  : usage_ledger_.finish_human(
                                        std::move(evidence->identity), std::move(evidence->facts),
                                        evidence->extent == Extent::submitted, evidence->success);
            bool retained = false;
            const bool retired =
                !receipt.cache_retirement ||
                std::holds_alternative<CacheTurnRetired>(*receipt.cache_retirement);
            if (receipt.accounting.code == usage::Code::ok && receipt.accounting.accepted &&
                evidence->success && evidence->extent == Extent::submitted && evidence->reminder)
                retained = record_human_reminder(
                    std::move(service), std::move(*evidence->reminder), reported, input,
                    retired ? joined->keepalive_token : 0, std::move(evidence->paid_usage),
                    std::move(evidence->actual_provider), std::move(evidence->cache_turn));
            if (joined->keepalive_token && !retained) {
                auto token = HostNumber{joined->keepalive_token};
                joined->keepalive_token = 0;
                joined->carrier.reset();
                if (joined->anthropic)
                    joined->anthropic->keepalive_available = false;
                drop_keepalive({token}, [receipt = std::make_unique<HumanCloseReceipt>(
                                             std::move(receipt)),
                                         done = std::move(done)](CloseResult released) mutable {
                    if (std::holds_alternative<Failure>(released))
                        std::fputs("native rejected paid cache carrier release refused\n", stderr);
                    done(std::move(*receipt));
                });
                return;
            }
        }
        done(std::move(receipt));
    }
    template <class Done> void close_human(HostNumber number, bool retain_cache, Done done) {
        auto [evidence, entry] = streams_.read([number](HostStreams const& streams) {
            return std::pair{streams.human_evidence(number), streams.lookup(number)};
        });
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
        close(
            number,
            [this, service = std::move(entry->service),
             evidence = std::make_unique<HumanUsageEvidence>(std::move(*evidence)),
             done = std::move(done)](CloseResult physical) mutable {
                HumanCloseReceipt receipt{std::move(physical)};
                if (!std::holds_alternative<Joined>(receipt.physical) ||
                    !evidence->compact_retirement) {
                    settle_human_join(std::move(service), std::move(evidence), std::move(receipt),
                                      std::move(done));
                    return;
                }
                // Paid compact has a private one-attempt scope. Resident scopes
                // instead belong to the dialogue turn, not to the stream.
                auto retirement = std::move(*evidence->compact_retirement);
                closed_cache_turns_.write(
                    [&retirement](auto& guard) { guard.insert(retirement.turn); });
                auto operation = service.retire_cache_turn(std::move(retirement));
                invoke(std::move(operation), Extent::not_submitted,
                       [this, service = std::move(service), evidence = std::move(evidence),
                        receipt = std::make_unique<HumanCloseReceipt>(std::move(receipt)),
                        done = std::move(done)](CacheRetireResult result) mutable {
                           if (std::holds_alternative<Failure>(result))
                               std::fputs("native paid compact cache turn retirement refused\n",
                                          stderr);
                           receipt->cache_retirement.emplace(std::move(result));
                           settle_human_join(std::move(service), std::move(evidence),
                                             std::move(*receipt), std::move(done));
                       });
            },
            accept_plan ? GenerationDisposition::accept : GenerationDisposition::discard,
            retain_carrier);
    }
    template <class Done> void accept_stream(HostNumber number, Done done) {
        auto turn = streams_.read(
            [number](HostStreams const& streams) { return streams.cache_turn(number); });
        if (cache_turn_closed(turn)) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::unknown,
                                          "native cache acceptance turn retired")));
            return;
        }
        close(number, std::move(done), GenerationDisposition::accept);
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
        auto slot =
            keepalive_.read([&](KeepaliveState const& value) -> std::optional<KeepaliveSlot> {
                if (!value.slot || value.slot->token.value != input.token.value ||
                    value.slot->endpoint != input.endpoint)
                    return {};
                return value.slot;
            });
        if (!slot || !input.timeout_ms ||
            !registry_.bind(input.endpoint).same_generation(slot->service) ||
            !left_current(slot->left)) {
            done(HostGenerateResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                                 "native keepalive token retired")));
            return;
        }
        auto number = streams_.write([service = slot->service, poll = input.poll,
                                      token = input.token](HostStreams& streams) mutable {
            return streams.prepare(std::move(service), poll, {}, {}, {}, {}, token);
        });
        if (!number) {
            done(HostGenerateResult(host_failure(FailureKind::unavailable)));
            return;
        }
        invoke(slot->service.prepare_keepalive({std::move(slot->ticket), input.timeout_ms}),
               Extent::not_submitted,
               [this, number = *number,
                done = std::move(done)](GenerateResult result) mutable noexcept {
                   if (auto* opened = std::get_if<StreamOpened>(&result)) {
                       streams_.write([number, lower = opened->id](HostStreams& streams) {
                           streams.publish(number, lower);
                       });
                       done(HostGenerateResult(HostOpened{number, opened->wire_bytes, -1,
                                                          std::move(opened->evidence)}));
                   } else {
                       streams_.write([number](HostStreams& streams) { streams.refuse(number); });
                       done(HostGenerateResult(std::move(std::get<Failure>(result))));
                   }
               });
    }
    void complete_paid() {
        auto work = std::move(paid_work_);
        if (!work)
            host_invariant("native paid action completion lost owner");
        work->done(std::move(work->receipt));
        if (paid_drain_) {
            auto resumed = std::move(*paid_drain_);
            paid_drain_.reset();
            defer(std::move(resumed));
        }
    }
    void observe_paid_evidence(ProviderResponseEvidence value) {
        auto& work = *paid_work_;
        if (value.usage) {
            if (!work.usage || !work.usage->final || value.usage->final)
                work.usage = std::move(value.usage);
        }
        if (value.actual_provider) {
            if (!work.provider.empty() && work.provider != *value.actual_provider)
                work.rejection = "provider_changed";
            else
                work.provider = std::move(*value.actual_provider);
        }
        if (value.input_transformations)
            for (auto const& item : *value.input_transformations)
                if (item.action == "removed" &&
                    (item.type == "reasoning" || item.reason == "prefix_mismatch"))
                    work.rejection = "reasoning_removed";
    }
    void finish_paid() {
        auto& work = *paid_work_;
        auto& receipt = work.receipt;
        const bool accepted = work.completed && work.head && *work.head >= 200 &&
                              *work.head < 300 && !work.stop && !receipt.failure &&
                              !receipt.physical_cleanup;
        auto evidence = work.usage ? reminder::settlement_usage(*work.usage) : keepalive::Usage{};
        if (work.stop && work.rejection.empty())
            work.rejection = "cancelled";
        auto& key = work.key;
        receipt.account = keepalive_account({keepalive::Action::settle,
                                             key.account,
                                             key.anchor.epoch,
                                             key.anchor.binding,
                                             reminder::clock_now(),
                                             work.started,
                                             {},
                                             evidence,
                                             accepted,
                                             std::move(work.provider),
                                             std::move(work.rejection),
                                             key.carrier});
        auto raw_usage = work.usage ? human_usage_facts(*work.usage) : usage::Facts{};
        const auto estimated = receipt.account.last_cost * receipt.account.terms.price / 1000000.;
        auto accounting = usage_ledger_.apply(usage::Attempt{
            std::move(work.identity),
            "keepalive:" + std::to_string(key.account) + ":" + std::to_string(work.attempt),
            accepted, true, std::move(raw_usage), estimated});
        receipt.accounting = accounting.code;
        receipt.accounted = accounting.accepted;
        receipt.accounting_observation.emplace(accounting.code == usage::Code::ok &&
                                                       accounting.accepted
                                                   ? usage_ledger_.apply(usage::ReadSnapshot{})
                                                   : std::move(accounting));
        const bool clean = receipt.account.code == keepalive::Code::ok &&
                           receipt.accounting == usage::Code::ok && receipt.accounted &&
                           !receipt.physical_cleanup;
        receipt.code = !clean                     ? PaidHeartbeatCode::failed
                       : receipt.account.accepted ? PaidHeartbeatCode::renewed
                                                  : PaidHeartbeatCode::stopped;
        if (!clean && paid_carrier_ && paid_carrier_->account == key.account &&
            paid_carrier_->token == key.carrier)
            if (keepalive_account({keepalive::Action::clear}).code != keepalive::Code::ok)
                std::fputs("native paid action failure account retirement refused\n", stderr);
        if (!clean || receipt.account.release_carrier) {
            drop_keepalive({{key.carrier}}, [this](CloseResult released) {
                if (auto* error = std::get_if<Failure>(&released)) {
                    paid_work_->receipt.carrier_cleanup.emplace(std::move(*error));
                    paid_work_->receipt.code = PaidHeartbeatCode::failed;
                }
                complete_paid();
            });
            return;
        }
        complete_paid();
    }
    void close_paid() {
        auto& work = *paid_work_;
        if (!work.stream) {
            finish_paid();
            return;
        }
        auto number = *work.stream;
        work.stream.reset();
        close(number, [this](CloseResult result) {
            if (auto* error = std::get_if<Failure>(&result))
                paid_work_->receipt.physical_cleanup.emplace(std::move(*error));
            finish_paid();
        });
    }
    void schedule_paid_next() {
        Task task{[this]() noexcept { paid_next(); }};
        if (ff_.try_dispatch_batch(&task, 1) == 1)
            return;
        paid_work_->receipt.failure =
            host_failure(FailureKind::unavailable, paid_work_->receipt.extent,
                         "native paid continuation admission refused");
        close_paid();
    }
    void paid_next() {
        auto& work = *paid_work_;
        if (work.stop) {
            close_paid();
            return;
        }
        if (work.receipt.extent == Extent::not_submitted) {
            auto const& key = work.key;
            auto settings = configure_cache({});
            auto permit =
                keepalive_account_.apply({keepalive::Action::current, key.account, key.anchor.epoch,
                                          key.anchor.binding, reminder::clock_now()});
            if (!settings.storage || !settings.current || !settings.current->enabled ||
                settings.current->mode != cache_configuration::Mode::keep_alive ||
                !permit.accepted || !heartbeat_current({key.carrier})) {
                work.receipt.failure = host_failure(FailureKind::closed, Extent::not_submitted,
                                                    "native paid carrier retired before pull");
                close_paid();
                return;
            }
            work.receipt.extent = Extent::unknown;
        }
        next_observed(*work.stream, [this](Observed result) {
            auto& work = *paid_work_;
            auto& receipt = work.receipt;
            if (auto* actual = std::get_if<HostObservation>(&result)) {
                if (auto* activity = std::get_if<Activity>(&actual->value)) {
                    if (activity->http_status)
                        work.head = activity->http_status;
                    if (activity->http_status || activity->wire_send ||
                        activity->first_socket_frame)
                        receipt.extent = Extent::submitted;
                    observe_paid_evidence(std::move(activity->evidence));
                    schedule_paid_next();
                    return;
                }
                if (auto* terminal = std::get_if<KeepaliveCompleted>(&actual->value)) {
                    work.completed = true;
                    receipt.extent = Extent::submitted;
                    observe_paid_evidence(std::move(terminal->evidence));
                } else if (auto* error = std::get_if<Failure>(&actual->value)) {
                    if (receipt.extent != Extent::submitted || error->extent == Extent::submitted)
                        receipt.extent = error->extent;
                    observe_paid_evidence(std::move(error->evidence));
                    receipt.failure.emplace(std::move(*error));
                } else if (std::holds_alternative<Cancelled>(actual->value))
                    work.stop = true;
                else
                    receipt.failure = host_failure(FailureKind::protocol, receipt.extent,
                                                   "unexpected paid cache observation");
            } else
                receipt.failure = host_failure(FailureKind::protocol, receipt.extent,
                                               "unexpected paid cache receipt");
            close_paid();
        });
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
            receipt.refusal = observation.paid_deadline
                                  ? std::get<keepalive::DeadlineRefusal>(*observation.paid_deadline)
                                  : keepalive::DeadlineRefusal::unavailable;
            done(std::move(receipt));
            return;
        }
        if (plan->key != command.key || plan->expires_at != command.expires_at ||
            plan->action != keepalive::Decision::heartbeat) {
            PaidHeartbeatReceipt receipt;
            receipt.refusal = keepalive::DeadlineRefusal::stale;
            done(std::move(receipt));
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
            receipt.refusal = identity ? keepalive::DeadlineRefusal::expired
                                       : keepalive::DeadlineRefusal::unavailable;
            done(std::move(receipt));
            return;
        }
        auto& key = command.key;
        auto admitted = keepalive_account_.apply(
            {keepalive::Action::begin, key.account, key.anchor.epoch, key.anchor.binding, now});
        if (!admitted.accepted) {
            PaidHeartbeatReceipt receipt;
            receipt.refusal = admitted.code == keepalive::Code::ok
                                  ? keepalive::DeadlineRefusal::no_action
                                  : keepalive::DeadlineRefusal::unavailable;
            receipt.account = std::move(admitted);
            done(std::move(receipt));
            return;
        }
        paid_work_ = std::make_unique<PaidWork>(PaidWork{
            std::move(command.key), std::move(*identity), now, admitted.attempts, std::move(done)});
        prepare_keepalive(
            {{paid_work_->key.carrier}, paid_work_->key.anchor.endpoint, 30000, false},
            [this](HostGenerateResult result) {
                if (auto* opened = std::get_if<HostOpened>(&result)) {
                    paid_work_->stream = opened->id;
                    schedule_paid_next();
                } else {
                    if (auto* error = std::get_if<Failure>(&result)) {
                        paid_work_->receipt.extent = error->extent;
                        paid_work_->receipt.failure.emplace(std::move(*error));
                    } else
                        paid_work_->receipt.failure =
                            host_failure(FailureKind::unavailable, Extent::not_submitted,
                                         "paid carrier opening refused");
                    finish_paid();
                }
            });
    }
    PaidHeartbeatCancelReceipt cancel_paid_heartbeat(PaidHeartbeatCancel command) {
        if (!paid_work_ || paid_work_->key != command.key || paid_work_->receipt.account.id)
            return {};
        paid_work_->stop = true;
        return {true};
    }
    template <class Done> void drop_keepalive(HostDropKeepalive input, Done done) {
        auto slot =
            keepalive_.write([input](KeepaliveState& value) -> std::optional<KeepaliveSlot> {
                if (!value.slot || value.slot->token.value != input.token.value)
                    return {};
                auto old = std::move(value.slot);
                value.slot.reset();
                return old;
            });
        if (!slot) {
            done(CloseResult(Joined{})); // idempotent, never drops a different token
            return;
        }
        invoke(slot->service.drop_keepalive({std::move(slot->ticket)}), Extent::not_submitted,
               std::move(done));
    }
    template <class Done> void configure_catalog(HostCatalogUpdate input, Done done) {
        if (pending_selection_ || pending_catalog_) {
            done(HostCatalogReceipt{HostCatalogCode::busy, endpoint_configuration_.generation()});
            return;
        }
        auto plan = endpoint_configuration_.prepare(std::move(input));
        if (plan.receipt.code != HostCatalogCode::ok) {
            done(std::move(plan.receipt));
            return;
        }
        pending_catalog_.emplace(std::move(plan));
        auto publish = [this, done](CloseResult retired) mutable noexcept {
            if (auto* failure = std::get_if<Failure>(&retired)) {
                done(fail_catalog(std::move(*failure)));
                return;
            }
            pending_catalog_->receipt.transports_retired =
                endpoint_configuration_.generation() != 0;
            EndpointIds ids;
            for (auto const& [id, row] : pending_catalog_->entries)
                ids.values.push_back(id);
            auto retained = retain(std::move(ids));
            if (!retained) {
                done(fail_catalog(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                               "native endpoint catalogue retention refused")));
                return;
            }
            auto result = endpoint_configuration_.commit(std::move(*pending_catalog_));
            pending_catalog_.reset();
            done(std::move(result));
        };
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
        auto old = keepalive_.write([](KeepaliveState& value) {
            value.latest_capture = {};
            auto result = std::move(value.slot);
            value.slot.reset();
            return result;
        });
        auto retire = [this, publish = std::move(publish)](CloseResult released) mutable noexcept {
            if (std::holds_alternative<Failure>(released)) {
                publish(std::move(released));
                return;
            }
            activate_endpoint("", std::move(publish));
        };
        if (old)
            invoke(old->service.drop_keepalive({std::move(old->ticket)}), Extent::not_submitted,
                   std::move(retire));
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
        auto compiled = compile_bound_catalogue(read_endpoint_policies(std::move(value.policy)),
                                                value.expected_generation);
        if (auto* failure = std::get_if<HostEndpointPolicyInventory>(&compiled)) {
            done(HostPersistedCatalogueReceipt(std::move(*failure)));
            return;
        }
        configure_catalog(std::get<HostCatalogUpdate>(std::move(compiled)),
                          [done = std::move(done)](HostCatalogReceipt result) mutable {
                              done(HostPersistedCatalogueReceipt(std::move(result)));
                          });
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
        if (settings::detail::normalized_active(std::move(stored.value)) != expected.active)
            return {settings::Code::stale};
        if (!expected.active)
            return {};
        auto effective = settings::resolve_effort(settings_, std::move(*rules));
        if (!effective.storage)
            return std::move(effective.storage);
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
            done(std::move(out));
            return;
        }
        if (!generation || input.candidate.expected_generation != generation ||
            !input.candidate.policy.inventory.enabled_only) {
            done(std::move(out));
            return;
        }
        auto expected = input.expected_active.empty()
                            ? std::nullopt
                            : std::optional<std::string>(input.expected_active);
        auto selected = selection_.snapshot();
        if (!selected || selected->active != expected || selected->observed != selected->active) {
            done(std::move(out));
            return;
        }
        selected->route = endpoint_configuration_.effort_route(selected->active);
        auto old_rules = [&]() -> std::optional<settings::EffortQuery> {
            return expected ? endpoint_configuration_.effort_query(*expected, false, {})
                            : std::nullopt;
        };
        auto initial = refresh_selection_guard(*selected, old_rules());
        if (!initial) {
            out.code = Code::settings;
            out.storage = std::move(initial);
            done(std::move(out));
            return;
        }
        auto refuse = [&](Code code, HostPersistedCatalogueReceipt evidence) {
            // The old catalogue is still authoritative. Verify its admission
            // rather than reporting it ready if another settings writer raced.
            auto guard = refresh_selection_guard(*selected, old_rules());
            out.code = guard ? code : Code::settings;
            out.ready = bool(guard);
            out.catalogue.emplace(std::move(evidence));
            out.storage = std::move(guard);
            if (out.ready)
                out.selection = *selected;
            done(std::move(out));
        };
        auto compiled = compile_bound_catalogue(
            read_endpoint_policies(std::move(input.candidate.policy)), generation);
        if (auto* failed = std::get_if<HostEndpointPolicyInventory>(&compiled)) {
            refuse(Code::policy, HostPersistedCatalogueReceipt(std::move(*failed)));
            return;
        }
        auto candidate = std::get<HostCatalogUpdate>(std::move(compiled));
        auto conflict = [&] {
            HostCatalogReceipt receipt{HostCatalogCode::replay_conflict, generation};
            receipt.refused = input.expected_active;
            refuse(Code::catalogue, HostPersistedCatalogueReceipt(std::move(receipt)));
        };
        std::optional<settings::EffortQuery> candidate_rules;
        if (expected) {
            auto active = std::ranges::find_if(
                candidate.endpoints, [&](auto const& row) { return row.endpoint == *expected; });
            if (active == candidate.endpoints.end() || !active->generation_rules) {
                conflict();
                return;
            }
            auto const& rules = *active->generation_rules;
            candidate_rules.emplace(settings::EffortQuery{
                *expected, active->declared_levels, rules.allowed, rules.default_level, false, {}});
        }
        auto guard = refresh_selection_guard(*selected, std::move(candidate_rules));
        if (!guard) {
            if (guard.code == settings::Code::stale)
                conflict();
            else {
                auto old = refresh_selection_guard(*selected, old_rules());
                out.code = Code::settings;
                out.ready = bool(old);
                out.storage = std::move(guard);
                if (out.ready)
                    out.selection = std::move(*selected);
                done(std::move(out));
            }
            return;
        }
        // The existing catalogue publication owns compatibility checks,
        // exact transport retirement and the generation commit.
        configure_catalog(
            std::move(candidate), [this, selected = std::move(*selected),
                                   done = std::move(done)](HostCatalogReceipt receipt) mutable {
                HostCatalogueRefreshReceipt out{Code::catalogue, receipt.generation};
                out.published = receipt.code == HostCatalogCode::ok;
                auto effect_safe = receipt.code == HostCatalogCode::invalid ||
                                   receipt.code == HostCatalogCode::replay_conflict;
                out.catalogue.emplace(std::move(receipt));
                auto rules = selected.active
                                 ? endpoint_configuration_.effort_query(*selected.active, false, {})
                                 : std::nullopt;
                auto guard = refresh_selection_guard(selected, std::move(rules));
                out.storage = guard;
                out.ready = bool(guard) && (out.published || effect_safe);
                out.code = out.published ? (out.ready ? Code::ok : Code::post_commit)
                                         : (guard ? Code::catalogue : Code::settings);
                if (out.ready) {
                    selected.route = endpoint_configuration_.effort_route(selected.active);
                    out.selection = std::move(selected);
                }
                done(std::move(out));
            });
    }
    template <class Done>
    void prepare_selection(HostSelectionPrepare input, Done done,
                           std::optional<std::string> commit_timestamp = {}) {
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
        if (committed && !same_access_source(input.access, *committed)) {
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
            HostSelectionReceipt result{HostSelectionCode::storage};
            result.setting.storage = std::move(configured);
            done(std::move(result));
            return;
        }
        if (!selection_.matches_observed(input.expected_active) ||
            settings::detail::normalized_active(std::move(configured.value)) !=
                input.expected_active) {
            done(HostSelectionReceipt{HostSelectionCode::conflict});
            return;
        }
        pending_selection_ = std::make_unique<PendingSelection>(std::move(input));
        user_selected(
            pending_selection_->request.access,
            [this, done = std::move(done), commit_timestamp = std::move(commit_timestamp)](
                AccessSelectionResult access) mutable noexcept {
                if (auto* failure = std::get_if<Failure>(&access)) {
                    done(fail_selection(HostSelectionCode::effect, std::move(*failure)));
                    return;
                }
                auto disposition = std::get<AccessSelectionDisposition>(access);
                auto event = disposition == AccessSelectionDisposition::rearmed
                                 ? control::SelectionEffect::access_rearmed
                             : disposition == AccessSelectionDisposition::no_change
                                 ? control::SelectionEffect::access_no_change
                                 : control::SelectionEffect::access_not_applicable;
                if (pending_selection_->ledger.settle(event).code != control::SelectionCode::ok) {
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
                auto old = keepalive_.write([](KeepaliveState& value) {
                    value.latest_capture = {};
                    auto result = std::move(value.slot);
                    value.slot.reset();
                    return result;
                });
                auto retire = [this, done = std::move(done),
                               commit_timestamp = std::move(commit_timestamp)](
                                  CloseResult released) mutable noexcept {
                    if (auto* failure = std::get_if<Failure>(&released)) {
                        done(fail_selection(HostSelectionCode::effect, std::move(*failure)));
                        return;
                    }
                    activate_endpoint(
                        pending_selection_->request.access.input.endpoint,
                        [this, done = std::move(done),
                         commit_timestamp =
                             std::move(commit_timestamp)](CloseResult retired) mutable noexcept {
                            if (auto* failure = std::get_if<Failure>(&retired)) {
                                done(
                                    fail_selection(HostSelectionCode::effect, std::move(*failure)));
                                return;
                            }
                            if (pending_selection_->ledger.settle(control::SelectionEffect::retired)
                                    .code != control::SelectionCode::ok) {
                                done(fail_selection(HostSelectionCode::invalid));
                                return;
                            }
                            pending_selection_->receipt.transport_retired = true;
                            pending_selection_->receipt.ticket = next_selection_ticket_++;
                            if (commit_timestamp) {
                                auto command = HostSelectionFinish{
                                    pending_selection_->receipt.ticket,
                                    pending_selection_->request.digest,
                                    std::move(*commit_timestamp),
                                    pending_selection_->request.generation, false};
                                done(finish_selection(std::move(command)));
                            } else
                                done(pending_selection_->receipt);
                        });
                };
                if (old)
                    invoke(old->service.drop_keepalive({std::move(old->ticket)}),
                           Extent::not_submitted, std::move(retire));
                else
                    retire(CloseResult(Joined{}));
            });
    }
    template <class Done> void commit_selection(HostSelectionCommit input, Done done) {
        if (input.timestamp.empty()) {
            done(HostSelectionReceipt{HostSelectionCode::invalid});
            return;
        }
        prepare_selection(std::move(input.input), std::move(done), std::move(input.timestamp));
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
        commit_selection({{std::move(*access), std::move(value.input.expected_active),
                           std::move(value.input.level), std::move(value.input.target.digest),
                           value.input.target.generation},
                          std::move(value.timestamp)},
                         std::move(done));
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
            settings::SelectionReceipt storage{std::move(configured)};
            return fail_selection(HostSelectionCode::storage, {}, std::move(storage));
        }
        auto observed = settings::detail::normalized_active(std::move(configured.value));
        auto authorized = pending_selection_->ledger.authorize(
            {observed.value_or(""), std::move(input.digest), input.generation});
        if (authorized.code != control::SelectionCode::ok)
            return fail_selection(authorized.code == control::SelectionCode::conflict
                                      ? HostSelectionCode::conflict
                                      : HostSelectionCode::invalid);
        auto const& request = pending_selection_->request;
        auto storage = selection_.commit(
            settings_, settings::Commit{request.expected_active, request.access.input.endpoint,
                                        request.level, std::move(input.timestamp)});
        if (!storage.storage || storage.storage.extent != settings::Extent::committed)
            return fail_selection(HostSelectionCode::storage, {}, std::move(storage));
        auto result = std::move(pending_selection_->receipt);
        if (storage.view)
            storage.view->route = endpoint_configuration_.effort_route(storage.view->active);
        result.setting = std::move(storage);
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
        auto selected = registry_.on_user_selected(std::move(input.image), std::move(input.input),
                                                   {{}, {}, {}, secrets_});
        if (auto* immediate = std::get_if<AccessSelectionResult>(&selected)) {
            done(std::move(*immediate));
            return;
        }
        invoke(std::move(std::get<BoundInvocation<AccessSelectionResult>>(selected)),
               Extent::not_submitted, std::move(done));
    }
    template <class Done> void activate_endpoint(std::string endpoint, Done done) {
        auto services = registry_.settlement_services();
        if (!services) {
            done(CloseResult(host_failure(FailureKind::closed, Extent::not_submitted,
                                          "transport retirement registry unavailable")));
            return;
        }
        auto selected = registry_.bind(std::move(endpoint));
        if (selected)
            std::erase_if(services.value, [selected](BoundService const& service) {
                return selected.same_generation(service);
            });
        retire_transports(std::make_unique<TransportRetirement<Done>>(
            TransportRetirement<Done>{std::move(services.value), 0, {}, std::move(done)}));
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
        auto free = cache_retirements_.read([](auto const& slots) -> std::optional<std::size_t> {
            auto found = std::find(slots.begin(), slots.end(), nullptr);
            if (found == slots.end())
                return {};
            return static_cast<std::size_t>(found - slots.begin());
        });
        if (!free || next_cache_retirement_ == std::numeric_limits<std::uint64_t>::max()) {
            done(CacheRetireResult(host_failure(FailureKind::unavailable, Extent::not_submitted,
                                                "cache retirement owner slots exhausted")));
            return;
        }
        auto ticket = CacheRetirementTicket{*free, next_cache_retirement_++};
        closed_cache_turns_.write([turn = input.turn](auto& guard) { guard.insert(turn); });
        auto batch = std::make_unique<CacheRetirementCompletion<Done>>(
            ticket.incarnation, std::move(input), std::move(services.value), std::move(done));
        cache_retirements_.write([ticket, batch = std::move(batch)](auto& slots) mutable {
            if (slots[ticket.slot])
                host_invariant("native cache retirement slot reused");
            slots[ticket.slot] = std::move(batch);
        });
        retire_next(ticket);
    }
    template <class Done> void count(HostRequest input, Done done) {
        auto service = registry_.bind(std::move(input.endpoint));
        if (!service) {
            done(CountResult(host_failure(FailureKind::closed)));
            return;
        }
        auto decoded = decode_host_request(
            std::move(input.request), std::move(input.right_batch), std::move(input.frozen_tools),
            std::move(input.frozen_input), std::move(input.message_slots), input.resolved_policy,
            std::move(input.active_input));
        if (auto* error = std::get_if<Failure>(&decoded)) {
            done(CountResult(std::move(*error)));
            return;
        }
        bool split = std::get<ir::RequestRef>(decoded)->has_prefix();
        invoke(service.count({std::move(std::get<ir::RequestRef>(decoded)), input.timeout_ms,
                              CountMode::generation, split}),
               Extent::not_submitted, std::move(done));
    }
    template <class Done> void compact(HostCompact input, Done done) {
        auto service = registry_.bind(std::move(input.input.endpoint));
        if (!service) {
            done(CompactResult(host_failure(FailureKind::closed)));
            return;
        }
        auto decoded = decode_host_request(
            std::move(input.input.request), std::move(input.input.right_batch),
            std::move(input.input.frozen_tools), std::move(input.input.frozen_input),
            std::move(input.input.message_slots), input.input.resolved_policy,
            std::move(input.input.active_input));
        if (auto* error = std::get_if<Failure>(&decoded)) {
            done(CompactResult(std::move(*error)));
            return;
        }
        bool split = std::get<ir::RequestRef>(decoded)->has_prefix();
        invoke(service.compact({std::move(std::get<ir::RequestRef>(decoded)), input.target,
                                input.input.timeout_ms, split}),
               Extent::not_submitted, std::move(done));
    }
    template <class Done> void drain(Done done) {
        if (paid_work_) {
            if (paid_drain_) {
                done(RegistryJoin{{RegistryCode::invariant}});
                return;
            }
            paid_work_->stop = true;
            paid_drain_.emplace(Task{
                [this, done = std::move(done)]() mutable noexcept { drain(std::move(done)); }});
            return;
        }
        if (drain_.read([](auto const& batch) { return bool(batch); })) {
            done(RegistryJoin{{RegistryCode::invariant}});
            return;
        }
        auto completion = std::make_unique<DrainCompletion<Done>>(std::move(done));
        drain_.write([completion = std::move(completion)](auto& batch) mutable {
            batch = std::move(completion);
        });
        abandon_keepalive();
        (void)registry_.shutdown();
        delays_.drain([this]() {
            auto ids = streams_.read([](HostStreams const& streams) { return streams.open_ids(); });
            drain_.write(
                [ids = std::move(ids)](auto& batch) mutable { batch->ids = std::move(ids); });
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
    std::unique_ptr<ModelHostState> state_;
    std::size_t capacity_;
    // Legacy blocking edge retains a bounded inline pool. Size it from
    // the actual largest catalogue preparation value, not a hidden heap.
    ::pal::native_v1::detail::BlockingReplies<256, std::max<std::size_t>(
                                                       2048, sizeof(HostCataloguePrepared))>
        replies_;
    HostInit init_{};
    bool started_ = false;
    std::atomic<bool> accepting_{true};
    using PollIndex = std::map<std::uint64_t, std::unique_ptr<AsyncObservation>>;
    const std::thread::id consumer_ = std::this_thread::get_id();
    execution::OwnerCell<PollIndex> polls_;
    using NativeChannel = AsyncChannel<ModelAsyncResult>;
    // Lazily provision a bounded set of persistent operation channels. The
    // consumer owns each channel; the FF producer retains only its ticketed
    // port until it has release-published its final access.
    std::array<std::unique_ptr<NativeChannel>, 128> native_operations_;
    std::uint64_t native_owner_id_ = 0; // published once by ready_
    std::atomic<bool> native_operations_used_{false};
    bool on_consumer() const noexcept {
        return consumer_ == std::this_thread::get_id();
    }
    // Closed entries whose notification raced the producer's final access
    // remain exclusively owned here and are reclaimed without waiting.
    std::vector<std::unique_ptr<AsyncObservation>> retired_polls_;
    void collect_retired_polls() noexcept {
        std::erase_if(retired_polls_, [](auto const& channel) { return channel->reclaimable(); });
    }
    static void entry(void* raw) noexcept {
        static_cast<ModelHostLane*>(raw)->run();
    }
    void run() noexcept {
        auto owner = RecoveryOwnerId::mint();
        if (!owner) {
            init_ = {HostInitCode::identity, UV_EOVERFLOW};
            ready_.release();
            return;
        }
        if (auto error = uv_loop_init(&loop_); error) {
            init_ = {HostInitCode::loop, error};
            ready_.release();
            return;
        }
        ff_.emplace(std::nothrow, &loop_, capacity_ * 2 + 16, 16);
        if (ff_->error()) {
            init_ = {HostInitCode::executor, ff_->error()};
            ff_.reset();
            (void)uv_loop_close(&loop_);
            ready_.release();
            return;
        }
        native_owner_id_ = owner->value();
        state_ = std::make_unique<ModelHostState>(loop_, *ff_, capacity_, *owner);
        init_ = {HostInitCode::ok, 0};
        ready_.release();
        (void)uv_run(&loop_, UV_RUN_DEFAULT);
        state_.reset();
        if (uv_loop_close(&loop_))
            std::fputs("native model FF loop did not join\n", stderr);
    }
    template <class R, class F> R wait(F fn, R unavailable, R full, bool drain = false) noexcept {
        if (!init_ || (!drain && !accepting_.load(std::memory_order_acquire)))
            return unavailable;
        auto ticket = replies_.try_reserve();
        if (!ticket)
            return full;
        Task task{[this, ticket = *ticket, fn = std::move(fn)]() mutable noexcept {
            state_->collect();
            fn(*state_,
               [this, ticket](R value) noexcept { replies_.complete(ticket, std::move(value)); });
        }};
        if (ff_->try_dispatch_batch(&task, 1) != 1) {
            replies_.refuse(*ticket);
            return full;
        }
        return replies_.template take<R>(*ticket);
    }

  public:
    explicit ModelHostLane(std::size_t capacity = 16)
        : capacity_(capacity), replies_(capacity && capacity <= 128 ? capacity + 2 : 0) {
        if (!capacity_ || capacity_ > 128) {
            init_ = {HostInitCode::executor, UV_EINVAL};
            return;
        }
        if (auto error = uv_thread_create(&thread_, entry, this); error) {
            init_ = {HostInitCode::thread, error};
            return;
        }
        started_ = true;
        ready_.acquire();
    }
    ModelHostLane(ModelHostLane const&) = delete;
    ModelHostLane& operator=(ModelHostLane const&) = delete;
    ~ModelHostLane() {
        accepting_.store(false, std::memory_order_release);
        if (started_) {
            if (init_) {
                auto joined = wait<RegistryJoin>(
                    [](ModelHostState& state, auto done) { state.drain(std::move(done)); },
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
                for (auto& channel : native_operations_) {
                    if (!channel)
                        continue;
                    auto disposition = channel->after_producer_join();
                    if (disposition == PollRetire::abandoned)
                        std::fputs(
                            "native model host: abandoned native operation receipt after producer join\n",
                            stderr);
                    else if (disposition == PollRetire::unresolved)
                        std::fputs(
                            "native model host: missing native operation receipt after producer join\n",
                            stderr);
                }
                auto channels = polls_.write([](PollIndex& values) {
                    PollIndex owned;
                    owned.swap(values);
                    return owned;
                });
                for (auto const& [number, channel] : channels) {
                    (void)number;
                    auto disposition = channel->after_producer_join();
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
        if (!init_ || !accepting_.load(std::memory_order_acquire))
            return {{PollCode::unavailable}};
        for (std::size_t i = 0; i < capacity_; ++i) {
            auto& channel = native_operations_[i];
            if (!channel) {
                channel.reset(new (std::nothrow) NativeChannel());
                if (!channel)
                    return {{PollCode::unavailable}};
                auto opened = channel->opened();
                if (!opened.status) {
                    channel.reset();
                    return {opened.status};
                }
                native_operations_used_.store(true, std::memory_order_release);
            }
            if (!channel->reusable())
                continue;
            auto admitted = channel->preview();
            if (!admitted.status || !channel->admit(admitted.ticket))
                host_invariant("native model operation credit changed");
            auto producer = channel->producer(admitted.ticket);
            Task task{[this, producer, input = std::move(input)]() mutable noexcept {
                state_->collect();
                std::visit(
                    [this, producer](auto value) mutable {
                        using Input = decltype(value);
                        if constexpr (std::is_same_v<Input, HostCataloguePreparation>)
                            prepare_catalogue_on_lane(
                                *state_, std::move(value),
                                [producer](HostCataloguePrepared result) noexcept {
                                    producer.complete(
                                        ModelAsyncResult(std::in_place_type<HostCataloguePrepared>,
                                                         std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, RetainedGenerate>)
                            generate_retained_on_lane(
                                *state_, std::move(value),
                                [producer](HostGenerateResult result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<HostGenerateResult>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, BoundRetainedGenerate>)
                            generate_bound_on_lane(
                                *state_, std::move(value),
                                [producer](HostGenerateResult result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<HostGenerateResult>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, BoundHumanGenerate>)
                            generate_human_on_lane(
                                *state_, std::move(value),
                                [producer](HostGenerateResult result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<HostGenerateResult>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, BoundRetainedCount>)
                            open_bound_count_on_lane(
                                *state_, std::move(value),
                                [producer](HostBudgetOpening result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<HostBudgetOpening>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, PaidHeartbeat>)
                            state_->run_paid_heartbeat(
                                std::move(value), [producer](PaidHeartbeatReceipt result) noexcept {
                                    producer.complete(
                                        ModelAsyncResult(std::in_place_type<PaidHeartbeatReceipt>,
                                                         std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, PaidHeartbeatCancel>)
                            producer.complete(
                                ModelAsyncResult(std::in_place_type<PaidHeartbeatCancelReceipt>,
                                                 state_->cancel_paid_heartbeat(std::move(value))));
                        else if constexpr (std::is_same_v<Input, RetireCacheTurn>)
                            state_->retire_cache_turn(
                                std::move(value), [producer](CacheRetireResult result) mutable {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<CacheRetireResult>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, AsyncHumanClose>)
                            state_->close_human(
                                value.stream, value.retain_cache,
                                [producer, debug = value.prompt_debug,
                                 response = std::move(value.response), extent = value.extent,
                                 id = std::move(value.response_id), opaque = value.opaque_outcome](
                                    HumanCloseReceipt result) mutable noexcept {
                                    if (debug)
                                        result.debug_failure =
                                            opaque ? human_debug::opaque_outcome(*opaque, extent,
                                                                                 std::move(id))
                                                   : human_debug::outcome(std::move(response),
                                                                          extent, std::move(id));
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<HumanCloseReceipt>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, BoundOpaqueAdvance>)
                            state_->advance_bound_opaque(
                                std::move(value), [producer](CompactProgramResult result) noexcept {
                                    producer.complete(
                                        ModelAsyncResult(std::in_place_type<CompactProgramResult>,
                                                         std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, compact::Finish>)
                            producer.complete(
                                ModelAsyncResult(std::in_place_type<compact::FailureDisposition>,
                                                 state_->finish_compact(value)));
                        else if constexpr (std::is_same_v<Input, AsyncObserve>)
                            state_->next_observed(
                                value.stream,
                                [producer](Observed result) noexcept {
                                    producer.complete(ModelAsyncResult(std::in_place_type<Observed>,
                                                                       std::move(result)));
                                },
                                value.logical_poll);
                        else if constexpr (std::is_same_v<Input, AsyncCancel>)
                            state_->cancel(value.stream, [producer](CancelResult result) noexcept {
                                producer.complete(ModelAsyncResult(std::in_place_type<CancelResult>,
                                                                   std::move(result)));
                            });
                        else if constexpr (std::is_same_v<Input, AsyncClose>)
                            state_->close(value.stream, [producer](CloseResult result) noexcept {
                                producer.complete(ModelAsyncResult(std::in_place_type<CloseResult>,
                                                                   std::move(result)));
                            });
                        else if constexpr (std::is_same_v<Input, AsyncAccept>)
                            state_->accept_stream(
                                value.stream, [producer](CloseResult result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<CloseResult>, std::move(result)));
                                });
                        else if constexpr (std::is_same_v<Input, ModelControlInput>)
                            control_on_lane(
                                *state_, std::move(value),
                                [producer](ModelControlResult result) noexcept {
                                    producer.complete(ModelAsyncResult(
                                        std::in_place_type<ModelControlResult>, std::move(result)));
                                });
                    },
                    std::move(input));
            }};
            if (ff_->try_dispatch_batch(&task, 1) != 1) {
                if (!channel->refuse(admitted.ticket))
                    host_invariant("native model operation refusal credit changed");
                return {{PollCode::refused}};
            }
            return {{}, {native_owner_id_, i, admitted.ticket}, channel->opened().fd};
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
        return {result.status, std::move(result.value)};
    }
    PollAdmission begin_poll(HostNumber number, bool presentation = false) noexcept {
        if (!on_consumer())
            return {{PollCode::wrong_owner}};
        if (!init_ || !accepting_.load(std::memory_order_acquire))
            return {{PollCode::unavailable}};
        collect_retired_polls();
        // Reserve the consumer credit before FF admission. The capability
        // only submits to the stable SPSC channel, not the consumer registry.
        auto admission = polls_.write(
            [number](PollIndex& values)
                -> std::pair<PollAdmission, std::optional<AsyncObservation::Producer>> {
                auto found = values.find(number.value);
                if (found == values.end())
                    return {PollAdmission{{PollCode::missing}}, {}};
                auto admitted = found->second->preview();
                if (!admitted.status)
                    return {admitted, {}};
                if (!found->second->admit(admitted.ticket))
                    host_invariant("native model poll credit changed");
                return {admitted, found->second->producer(admitted.ticket)};
            });
        auto admitted = admission.first;
        if (!admitted.status)
            return admitted;
        auto producer = *admission.second;
        Task task{[this, producer, number, presentation]() mutable noexcept {
            state_->collect();
            if (presentation) {
                state_->next_presentation(number, producer);
                return;
            }
            state_->next_observed(
                number,
                [producer](Observed value) noexcept { producer.complete(std::move(value)); }, true);
        }};
        if (ff_->try_dispatch_batch(&task, 1) != 1) {
            polls_.write([number, ticket = admitted.ticket](PollIndex& values) {
                auto found = values.find(number.value);
                if (found == values.end() || !found->second->refuse(ticket))
                    host_invariant("native model poll refusal credit changed");
            });
            return {{PollCode::refused}};
        }
        return admitted;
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
        return polls_.write([key](PollIndex& values) -> ObservedPoll {
            auto found = values.find(key.stream.value);
            if (found == values.end())
                return {{PollCode::missing}};
            return found->second->take_observed(key.ticket);
        });
    }
    PollStatus close_poll(HostNumber number) noexcept {
        if (!on_consumer())
            return {PollCode::wrong_owner};
        collect_retired_polls();
        auto retired = polls_.write(
            [number](
                PollIndex& values) -> std::pair<PollStatus, std::unique_ptr<AsyncObservation>> {
                auto found = values.find(number.value);
                if (found == values.end())
                    return {PollStatus{PollCode::missing}, nullptr};
                auto closed = found->second->close();
                if (!closed)
                    return {closed, nullptr};
                auto channel = std::move(found->second);
                values.erase(found);
                return {closed, std::move(channel)};
            });
        if (retired.second && !retired.second->reclaimable())
            retired_polls_.push_back(std::move(retired.second));
        return retired.first;
    }
    LeftReceipt prepare_left(LeftUpdate value) noexcept {
        return wait<LeftReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.prepare_left(std::move(value)));
            },
            {LeftCode::stale, "native model host closed"},
            {LeftCode::capacity, "native model host queue full"});
    }
    LeftReceipt synchronize_left(LeftSync value) noexcept {
        return wait<LeftReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.synchronize_left(std::move(value)));
            },
            {LeftCode::stale, "native model host closed"},
            {LeftCode::capacity, "native model host queue full"});
    }
    budget::Reply measure_budget(budget::Input value) noexcept {
        return wait<budget::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.measure_budget(std::move(value)));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    budget::SwitchAssessmentReply measure_switch_advice(budget::SwitchAssessment value) noexcept {
        return wait<budget::SwitchAssessmentReply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.measure_switch_advice(std::move(value)));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    budget::CountPlan plan_count_request(budget::PlanningInput input) noexcept {
        return plan_request(std::move(input), false, false).budget.count;
    }
    budget::GenerationBudget plan_generation_budget(budget::PlanningInput input) noexcept {
        return plan_request(std::move(input), true, false).budget;
    }

    budget::PreparedGeneration prepare_generation(budget::PrepareGeneration input) noexcept {
        return plan_request(std::move(input.budget), input.retain_usage, true);
    }

    HostCatalogueSwitchReceipt assess_catalogue_switch(HostCatalogueSwitchQuery input) noexcept {
        return wait<HostCatalogueSwitchReceipt>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                assess_catalogue_switch_on_lane(state, std::move(input), std::move(done));
            },
            {{HostCatalogCode::closed}}, {{HostCatalogCode::busy}});
    }

  private:
    template <class Done>
    static void assess_catalogue_switch_on_lane(ModelHostState& state,
                                                HostCatalogueSwitchQuery input, Done done) {
        auto unbound = [](budget::Input const& value) {
            auto* guard = std::get_if<std::string>(&value.replay_policy);
            auto* scope = std::get_if<std::string>(&value.boundary);
            return value.key.scope.empty() && scope && scope->empty() && guard && guard->empty() &&
                   !value.resolved_policy &&
                   (!value.surface || !value.surface->policy.max_output_tokens) &&
                   !value.generation_call;
        };
        if (input.policy.persist || input.policy.authorized_output_ceiling ||
            !input.history.limits.catalogue_owned || input.history.limits.verify ||
            input.history.request.key.endpoint != input.policy.endpoint ||
            !unbound(input.history.request) ||
            (input.fixed &&
             (input.fixed->key.endpoint != input.policy.endpoint || !unbound(*input.fixed))) ||
            (!input.fixed &&
             (input.handoff || input.incompatible || input.history.request.preamble != "[]" ||
              !input.history.request.stable.empty() || input.history.request.right_batch ||
              input.history.request.frozen_input || input.history.request.active_input))) {
            done(HostCatalogueSwitchReceipt{{HostCatalogCode::invalid}});
            return;
        }
        auto admission = state.compile_catalog_policy(std::move(input.policy));
        if (admission.code != HostCatalogCode::ok || !admission.storage ||
            admission.result.decision.code != policy::Code::ok) {
            done(HostCatalogueSwitchReceipt{std::move(admission)});
            return;
        }
        if (!admission.result.resolved || !admission.replay_pin ||
            !admission.replay_pin->policy().history) {
            done(HostCatalogueSwitchReceipt{{HostCatalogCode::invalid}});
            return;
        }
        auto resolved = *admission.result.resolved;
        auto const& declared = admission.replay_pin->policy();
        auto bound_model = declared.catalog && state.bound_mount(*declared.catalog)
                               ? std::optional<std::string>(declared.target.model)
                               : std::nullopt;
        auto bind = [resolved, bound_model = std::move(bound_model)](budget::Input& request) {
            if (!request.surface) {
                request.resolved_policy = resolved;
                return;
            }
            if (bound_model)
                request.surface->model_hint = *bound_model;
            auto& target = request.surface->policy;
            target.max_output_tokens = resolved.max_output_tokens;
            target.thinking_level = resolved.thinking_level;
            target.thinking_budget_tokens = resolved.thinking_budget_tokens;
            target.thinking_selection = resolved.thinking_selection;
            target.reasoning_context = resolved.reasoning_context;
        };
        bind(input.history.request);
        auto pin = *admission.replay_pin;
        auto source = state.active_catalogue_model();
        auto target = pin.policy().target.model;
        if (!input.fixed) {
            auto result =
                assess_materialized_switch(state, std::move(input.history), std::move(pin),
                                           std::move(source), std::move(target));
            done(HostCatalogueSwitchReceipt{std::move(admission), std::move(result)});
            return;
        }
        bind(*input.fixed);
        auto checked =
            input.history
                .request; // immutable pins; detached switch view, never a generation permit
        input.history.request.key.scope = "pal:control:model-switch:history";
        input.history.request.replay_policy = replay::GuardUse{pin, false, true, std::nullopt};
        checked.replay_policy = replay::GuardUse{pin, true, false, pin.policy().history};
        input.fixed->replay_policy = replay::GuardUse{pin, false, false, pin.policy().history};
        measure_planned(
            state, std::move(input.history), false, false,
            [&state, admission = std::move(admission), checked = std::move(checked),
             fixed = std::move(*input.fixed), source = std::move(source),
             target = std::move(target), handoff = input.handoff, incompatible = input.incompatible,
             done = std::move(done)](budget::PreparedGeneration prepared) mutable {
                auto const& plan = prepared.budget.count.plan;
                if (!plan.measured) {
                    done(HostCatalogueSwitchReceipt{
                        std::move(admission), budget::SwitchAssessmentReply{
                                                  plan.measured.code, plan.measured.diagnostic}});
                    return;
                }
                if (!plan.policy.admission || plan.policy.terms) {
                    done(HostCatalogueSwitchReceipt{
                        std::move(admission),
                        budget::SwitchAssessmentReply{
                            budget::Code::invalid, "native switch budget omitted local verdict"}});
                    return;
                }
                auto advice = *plan.policy.admission;
                auto result = state.measure_switch_advice(
                    {std::move(checked),
                     std::move(fixed),
                     {source.value_or(""), std::move(target), bool(source), handoff, incompatible,
                      advice.compact_required, plan.policy.target, 0,
                      advice.basis.reserved_output}});
                done(HostCatalogueSwitchReceipt{std::move(admission), std::move(result)});
            });
    }
    template <class Done>
    static void control_on_lane(ModelHostState& state, ModelControlInput input, Done done) {
        std::visit(
            [&state, done = std::move(done)](auto value) mutable {
                using Input = decltype(value);
                if constexpr (std::is_same_v<Input, settings::Configure>)
                    done(ModelControlResult(
                        state.apply_settings(settings::Command(std::move(value)))));
                else if constexpr (std::is_same_v<Input, HostCatalogueSettingsQuery>)
                    done(ModelControlResult(state.capture_catalogue_settings(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostCatalogueViewQuery>)
                    done(ModelControlResult(state.read_catalogue_view(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostTextEndpointQuery>)
                    done(ModelControlResult(state.capture_text_endpoint(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostCatalogueRouteQuery>)
                    done(ModelControlResult(state.read_catalogue_binding(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostCatalogueEffortRead>)
                    done(ModelControlResult(state.read_catalogue_effort(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostCatalogueEffortCommit>)
                    done(ModelControlResult(state.write_catalogue_effort(std::move(value))));
                else if constexpr (std::is_same_v<
                                       Input,
                                       ::pal::native_v1::model::cache_configuration::Command>)
                    done(ModelControlResult(state.configure_cache_observed(std::move(value))));
                else if constexpr (std::is_same_v<Input, HostCatalogueSwitchQuery>)
                    assess_catalogue_switch_on_lane(
                        state, std::move(value),
                        [done = std::move(done)](HostCatalogueSwitchReceipt result) mutable {
                            done(ModelControlResult(std::move(result)));
                        });
                else if constexpr (std::is_same_v<Input, HostSelectionCommit>)
                    state.commit_selection(
                        std::move(value),
                        [done = std::move(done)](HostSelectionReceipt result) mutable {
                            done(ModelControlResult(std::move(result)));
                        });
                else if constexpr (std::is_same_v<Input, HostBoundSelectionCommit>)
                    state.commit_bound_selection(
                        std::move(value),
                        [done = std::move(done)](HostSelectionReceipt result) mutable {
                            done(ModelControlResult(std::move(result)));
                        });
                else if constexpr (std::is_same_v<Input, HostCatalogueRefreshQuery>)
                    state.refresh_persisted_catalogue(
                        std::move(value),
                        [done = std::move(done)](HostCatalogueRefreshReceipt result) mutable {
                            done(ModelControlResult(std::move(result)));
                        });
            },
            std::move(input));
    }
    template <class Done>
    static void prepare_catalogue_on_lane(ModelHostState& state, HostCataloguePreparation input,
                                          Done done) {
        auto& request = input.budget.request;
        auto* empty_guard = std::get_if<std::string>(&request.replay_policy);
        auto* profile = std::get_if<budget::BoundaryProfile>(&request.boundary);
        if (((input.semantic_checkpoint || input.opaque_checkpoint) && input.policy.persist) ||
            (input.semantic_checkpoint && input.opaque_checkpoint) ||
            (input.portable_handoff && !input.semantic_checkpoint) ||
            (input.opaque_successor && !input.opaque_checkpoint) ||
            (input.hot_compact && (!input.semantic_checkpoint || input.portable_handoff ||
                                   input.budget.limits.verify)) ||
            request.key.endpoint != input.policy.endpoint || !input.budget.limits.catalogue_owned ||
            !empty_guard || !empty_guard->empty() || request.resolved_policy ||
            (request.surface && request.surface->policy.max_output_tokens) ||
            (profile && (profile->generation != input.policy.generation ||
                         profile->configuration != input.policy.digest)) ||
            (input.compact &&
             (!input.retain_input || input.retain_usage || input.budget.limits.verify)) ||
            (input.generation_call.value &&
             (!input.retain_input || input.compact ||
              !state.can_prepare_generation_call(input.generation_call, input.policy.endpoint,
                                                 input.policy.generation)))) {
            done(HostCataloguePrepared{{HostCatalogCode::invalid}});
            return;
        }
        if (input.require_active_route) {
            auto route = state.select_catalogue_route({input.policy.generation, {}, false});
            if (route.code != HostCatalogCode::ok ||
                route.endpoint != std::optional<std::string>(input.policy.endpoint)) {
                done(HostCataloguePrepared{
                    {route.code == HostCatalogCode::ok ? HostCatalogCode::stale : route.code}});
                return;
            }
        }
        request.generation_call = input.generation_call.value;
        auto admission = state.compile_catalog_policy(std::move(input.policy));
        if (admission.code != HostCatalogCode::ok || !admission.storage ||
            admission.result.decision.code != policy::Code::ok) {
            done(HostCataloguePrepared{std::move(admission)});
            return;
        }
        if (!admission.result.resolved || !admission.replay_pin ||
            (input.check_history && !admission.replay_pin->policy().history)) {
            done(HostCataloguePrepared{{HostCatalogCode::invalid}});
            return;
        }
        if (input.semantic_checkpoint || input.opaque_checkpoint) {
            auto issue = replay::compact_source_issue(request.frozen_input);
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
        ir::FrozenInput semantic_prefix;
        if (input.semantic_checkpoint) {
            auto const& policy = admission.replay_pin->policy();
            auto route = policy.catalog ? state.compact_route(*policy.catalog) : std::nullopt;
            auto handoff = input.portable_handoff && policy.catalog &&
                           state.valid_handoff(*policy.catalog, *input.portable_handoff);
            if (input.hot_compact) {
                auto checked = policy.catalog
                                   ? state.check_hot_compact(*input.hot_compact, *policy.catalog)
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
                !request.frozen_input || request.active_input || request.right_batch ||
                !request.stable.empty() || !request.right.empty() || request.preamble != "[]" ||
                !request.surface ||
                !valid_semantic_compact_tools(request.frozen_tools,
                                              request.surface->policy.tool_choice) ||
                (input.hot_compact ? request.key.scope != "pal:resident"
                                   : !request.key.scope.starts_with("compact:")) ||
                request.surface->logical_scope_id != request.key.scope ||
                !request.surface->request_instructions.empty()) {
                done(HostCataloguePrepared{{HostCatalogCode::invalid}});
                return;
            }
            semantic_prefix = request.frozen_input;
        }
        ir::FrozenInput opaque_prefix;
        if (input.opaque_checkpoint) {
            auto const& policy = admission.replay_pin->policy();
            auto route = policy.catalog ? state.compact_route(*policy.catalog) : std::nullopt;
            if (!route || route->mode != HostCompactMode::opaque_window ||
                !input.require_active_route || !input.retain_input || input.retain_usage ||
                !input.check_route || !input.check_history || input.compact ||
                input.generation_call.value || !request.frozen_input || request.active_input ||
                request.right_batch ||
                (request.frozen_tools &&
                 (!route->retain_tools || !request.frozen_tools->unique_names)) ||
                !request.stable.empty() || !request.right.empty() || request.preamble != "[]" ||
                !request.surface || request.surface->policy.tool_choice != "none" ||
                !request.key.scope.starts_with("compact:") ||
                request.surface->logical_scope_id != request.key.scope ||
                !request.surface->request_instructions.empty() ||
                !request.surface->suffix.empty() || input.budget.limits.verify ||
                !input.budget.limits.compact ||
                !replay::ordinary_successor_layout(input.opaque_successor, policy.history)) {
                done(HostCataloguePrepared{{HostCatalogCode::invalid}});
                return;
            }
            opaque_prefix = request.frozen_input;
            // The committed configuration digest includes assembly/strategy
            // image revisions. It replaces the former Python adapter identity.
            input.compact.emplace(CatalogueCompactIntent{
                false, false,
                compact::MarkerRoute{policy.target.model, policy.origin,
                                     "native-assembly.v1:" + policy.catalog->digest,
                                     compact::native_decimal_ranges(), policy.target.shape}});
        }
        auto resolved = *admission.result.resolved;
        request.replay_policy = replay::GuardUse{
            *admission.replay_pin, input.check_route, true,
            input.check_history ? admission.replay_pin->policy().history : std::nullopt};
        if (request.surface) {
            auto const& declared = admission.replay_pin->policy();
            if (declared.catalog && state.bound_mount(*declared.catalog))
                request.surface->model_hint = declared.target.model;
            auto& target = request.surface->policy;
            target.max_output_tokens = resolved.max_output_tokens;
            target.thinking_level = resolved.thinking_level;
            target.thinking_budget_tokens = resolved.thinking_budget_tokens;
            target.thinking_selection = resolved.thinking_selection;
            target.reasoning_context = resolved.reasoning_context;
        } else
            request.resolved_policy = resolved;
        measure_planned(
            state, std::move(input.budget), input.retain_usage, input.retain_input,
            [&state, call = input.generation_call, admission = std::move(admission),
             compact = std::move(input.compact), semantic_prefix = std::move(semantic_prefix),
             opaque_prefix = std::move(opaque_prefix),
             opaque_successor = std::move(input.opaque_successor),
             handoff = std::move(input.portable_handoff), hot = std::move(input.hot_compact),
             done = std::move(done)](budget::PreparedGeneration prepared) mutable {
                const auto hot_checked =
                    hot ? std::optional(budget::PaidHotCompactCheck::ok) : std::nullopt;
                if (opaque_prefix && prepared.input) {
                    prepared.input->opaque_prefix = std::move(opaque_prefix);
                    prepared.input->opaque_successor = std::move(opaque_successor);
                }
                if (semantic_prefix && prepared.input) {
                    prepared.input->semantic_prefix = std::move(semantic_prefix);
                    prepared.input->semantic_handoff = std::move(handoff);
                    prepared.input->hot_compact = std::move(hot);
                    prepared.input->recovery.reset();
                }
                if (call.value && !state.seal_generation_budget(call, prepared)) {
                    done(HostCataloguePrepared{
                        std::move(admission),
                        {},
                        {0},
                        host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                     "native generation measurement seal refused")});
                    return;
                }
                if (compact && prepared.input) {
                    auto started = state.begin_compact({*prepared.input, compact->pending,
                                                        compact->tail, std::move(compact->replay)});
                    if (auto* failure = std::get_if<Failure>(&started)) {
                        done(HostCataloguePrepared{
                            std::move(admission), {}, {0}, std::move(*failure)});
                        return;
                    }
                    done(HostCataloguePrepared{std::move(admission), std::move(prepared),
                                               std::get<compact::AttemptId>(started)});
                    return;
                }
                done(HostCataloguePrepared{
                    std::move(admission), std::move(prepared), {0}, {}, hot_checked});
            });
    }

  public:
    HostCataloguePrepared prepare_catalogue_request(HostCataloguePreparation input) noexcept {
        return wait<HostCataloguePrepared>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                prepare_catalogue_on_lane(state, std::move(input), std::move(done));
            },
            {{HostCatalogCode::closed}}, {{HostCatalogCode::busy}});
    }

    PreparedCompact prepare_compact_generation(PrepareCompactGeneration input) noexcept {
        if (input.budget.limits.verify)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "compact source preparation cannot count");
        return wait<PreparedCompact>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                auto pending = input.pending;
                auto tail = input.tail;
                measure_planned(
                    state, std::move(input.budget), false, true,
                    [&state, pending, tail, replay = std::move(input.replay),
                     done = std::move(done)](budget::PreparedGeneration prepared) mutable {
                        if (!prepared.input) {
                            done(PreparedCompact(PreparedCompactGeneration{std::move(prepared)}));
                            return;
                        }
                        auto started = state.begin_compact(
                            {*prepared.input, pending, tail, std::move(replay)});
                        if (auto* failure = std::get_if<Failure>(&started)) {
                            done(PreparedCompact(std::move(*failure)));
                            return;
                        }
                        done(PreparedCompact(PreparedCompactGeneration{
                            std::move(prepared), std::get<compact::AttemptId>(started)}));
                    });
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }

  private:
    // Explicit materialized control input. The single decode owns the detached
    // request; the fixed view is a local semantic projection, not a new L pin.
    static budget::SwitchAssessmentReply
    assess_materialized_switch(ModelHostState& state, budget::PlanningInput input,
                               replay::PolicyPin pin, std::optional<std::string> source,
                               std::string target) {
        auto endpoint = input.request.key.endpoint;
        input.request.key.scope = "pal:control:model-switch:history";
        input.request.replay_policy = replay::GuardUse{pin, false, true, std::nullopt};
        auto measured = state.measure_request(std::move(input.request));
        if (!measured.reply)
            return {measured.reply.code, measured.reply.diagnostic};
        if (!measured.right || measured.right->has_prefix())
            return {budget::Code::invalid, "materialized switch input has a native prefix"};
        auto limits = state.bind_budget_limits(input.limits, measured.catalog, measured.right);
        if (auto* refused = std::get_if<budget::Reply>(&limits))
            return {refused->code, refused->diagnostic};
        bool handoff = false, incompatible = false;
        std::vector<ir::Message> fixed_messages;
        for (auto const& message : *measured.right->messages) {
            if (message.prompt_region == ir::Region::settled_history)
                handoff |=
                    (message.replay && message.replay->payload.contains("_pal_compaction")) ||
                    (message.semantic_kind != "conversation_continuity" &&
                     message.semantic_kind != "runtime_context_summary");
            else
                fixed_messages.push_back(message);
            incompatible |= !message.replay && replay::has_opaque(ir::MessageView(message));
        }
        auto sealed = ir::NativeValues::seal_messages(std::move(fixed_messages));
        if (auto* error = std::get_if<ir::Error>(&sealed)) {
            auto refused = budget::reply_error(*error);
            return {refused.code, refused.diagnostic, budget::SwitchStage::fixed};
        }
        auto fixed_request = *measured.right;
        fixed_request.messages = std::move(std::get<ir::MessageBatch>(sealed));
        auto fixed = ir::NativeValues::seal_request(std::move(fixed_request));
        if (auto* error = std::get_if<ir::Error>(&fixed)) {
            auto refused = budget::reply_error(*error);
            return {refused.code, refused.diagnostic, budget::SwitchStage::fixed};
        }
        auto request_view = [endpoint](replay::GuardUse guard) {
            budget::Input view;
            view.key = {endpoint, ""};
            view.boundary = std::string{};
            view.preamble = "[]";
            view.replay_policy = std::move(guard);
            return view;
        };
        budget::SwitchAssessmentReply result{
            budget::Code::invalid, "native materialized switch budget omitted local verdict"};
        // The constexpr budget policy is synchronous, as in measure_planned.
        budget::plan_budget(measured.reply, std::get<budget::Limits>(std::move(limits)),
                            [&](budget::Planned plan) noexcept {
                                if (!plan.measured) {
                                    result = {plan.measured.code, plan.measured.diagnostic};
                                    return;
                                }
                                if (!plan.policy.admission || plan.policy.terms)
                                    return;
                                auto advice = *plan.policy.admission;
                                result = state.measure_switch_advice(
                                    {request_view({pin, true, false, pin.policy().history}),
                                     request_view({pin, false, false, pin.policy().history}),
                                     {source.value_or(""), std::move(target), bool(source), handoff,
                                      incompatible, advice.compact_required, plan.policy.target, 0,
                                      advice.basis.reserved_output}},
                                    std::move(measured.right),
                                    std::move(std::get<ir::RequestRef>(fixed)));
                            });
        return result;
    }
    template <class Done>
    static void measure_planned(ModelHostState& state, budget::PlanningInput input,
                                bool retain_usage, bool retain_input, Done done) {
        auto measured =
            state.measure_request(std::move(input.request), retain_usage, {}, retain_input);
        auto limits = input.limits;
        if (measured.reply) {
            auto bound = state.bind_budget_limits(limits, measured.catalog, measured.right);
            if (auto* refused = std::get_if<budget::Reply>(&bound)) {
                done(budget::PreparedGeneration(refused->code, refused->diagnostic));
                return;
            }
            limits = std::get<budget::Limits>(bound);
        }
        // The constexpr policy runs to completion in this stack frame.
        budget::plan_budget(
            measured.reply, limits,
            [&measured, &done, retain_input, limits](budget::Planned plan) noexcept {
                std::optional<budget::GenerateSeed> generation;
                if (retain_input && plan.measured)
                    generation.emplace(budget::GenerateSeed{
                        measured.endpoint,
                        measured.right,
                        {limits.standard},
                        {limits.window, limits.max_input, limits.standard, plan.measured.estimate,
                         plan.policy.target},
                        measured.active_input,
                        measured.recovery ? std::optional<budget::RecoverySeed>(
                                                budget::RecoverySeed{measured.recovery, limits})
                                          : std::nullopt,
                        measured.catalog});
                std::optional<budget::CountSeed> seed;
                if (plan.policy.terms)
                    seed.emplace(budget::CountSeed{
                        std::move(measured.endpoint), std::move(measured.right), *plan.policy.terms,
                        measured.active_input, std::move(measured.catalog),
                        measured.recovery ? measured.recovery->generation_call : 0});
                done(budget::PreparedGeneration{
                    {{std::move(plan), std::move(seed)}, std::move(measured.usage)},
                    std::move(generation)});
            });
    }
    budget::PreparedGeneration plan_request(budget::PlanningInput input, bool retain_usage,
                                            bool retain_input) noexcept {
        return wait<budget::PreparedGeneration>(
            [input = std::move(input), retain_usage, retain_input](ModelHostState& state,
                                                                   auto done) mutable {
                measure_planned(state, std::move(input), retain_usage, retain_input,
                                std::move(done));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }

  public:
    budget::Planned plan_budget(budget::PlanningInput input) noexcept {
        return wait<budget::Planned>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                budget::plan_budget(state.measure_budget(std::move(input.request)), input.limits,
                                    std::move(done));
            },
            {{budget::Code::closed, "native model host closed"}, {}},
            {{budget::Code::capacity, "native model host queue full"}, {}});
    }
    budget::Reply remember_budget(budget::Remember value) noexcept {
        return wait<budget::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.remember_budget(std::move(value)));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    budget::Reply remember_usage(budget::RememberUsage value) noexcept {
        return wait<budget::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.remember_usage(std::move(value)));
            },
            {budget::Code::closed, "native model host closed"},
            {budget::Code::capacity, "native model host queue full"});
    }
    LeftReceipt forget_left(LeftAccess value) noexcept {
        return wait<LeftReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.forget_left(std::move(value)));
            },
            {LeftCode::stale, "native model host closed"},
            {LeftCode::capacity, "native model host queue full"});
    }
    MountReply mount(MountInput value) noexcept {
        return mount_config(MountRequest(std::move(value)));
    }
    MountReply mount_config(MountRequest value) noexcept {
        return wait<MountReply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.mount(std::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    CloseResult configure_secrets(security::SecretStoreSetup input) noexcept {
        return wait<CloseResult>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                done(state.configure_secrets(std::move(input)));
            },
            CloseResult(host_failure(FailureKind::closed, Extent::not_submitted)),
            CloseResult(host_failure(FailureKind::unavailable, Extent::not_submitted)));
    }
    RegistryStatus retire(std::string endpoint) noexcept {
        return wait<RegistryStatus>(
            [endpoint = std::move(endpoint)](ModelHostState& state, auto done) mutable {
                done(state.retire(std::move(endpoint)));
            },
            {RegistryCode::closed}, {RegistryCode::capacity});
    }
    RegistryStatus retain(EndpointIds endpoints) noexcept {
        return wait<RegistryStatus>(
            [endpoints = std::move(endpoints)](ModelHostState& state, auto done) mutable {
                done(state.retain(std::move(endpoints)));
            },
            {RegistryCode::closed}, {RegistryCode::capacity});
    }
    DelayOpened begin_delay(DelayMilliseconds value) noexcept {
        return wait<DelayOpened>(
            [value](ModelHostState& state, auto done) { done(state.begin_delay(value)); },
            {{PollCode::unavailable}}, {{PollCode::overflow}});
    }
    DelayTaken take_delay(HostNumber id) noexcept {
        return wait<DelayTaken>(
            [id](ModelHostState& state, auto done) { done(state.take_delay(id)); },
            {{PollCode::unavailable}}, {{PollCode::busy}});
    }
    PollStatus cancel_delay(HostNumber id) noexcept {
        return wait<PollStatus>(
            [id](ModelHostState& state, auto done) { done(state.cancel_delay(id)); },
            {PollCode::unavailable}, {PollCode::busy});
    }
    usage::Reply apply_usage(usage::Command value) noexcept {
        return wait<usage::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.apply_usage(std::move(value)));
            },
            {usage::Code::unavailable}, {usage::Code::busy});
    }
    endpoints::Inventory read_endpoint_catalog(endpoints::Query value) noexcept {
        return wait<endpoints::Inventory>(
            [value](ModelHostState& state, auto done) mutable {
                done(state.read_endpoint_catalog(value));
            },
            {settings::Code::unavailable, 0, "native model owner closed"},
            {settings::Code::busy, 0, "native model owner queue full"});
    }
    endpoints::DeclarationInventory read_endpoint_declarations(endpoints::Query value) noexcept {
        return wait<endpoints::DeclarationInventory>(
            [value](ModelHostState& state, auto done) mutable {
                done(state.read_endpoint_declarations(value));
            },
            {settings::Code::unavailable, 0, "native model host closed"},
            {settings::Code::busy, 0, "native model host queue full"});
    }
    HostEndpointPolicyInventory read_endpoint_policies(HostEndpointPolicyQuery value) noexcept {
        return wait<HostEndpointPolicyInventory>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_endpoint_policies(std::move(value)));
            },
            {HostEndpointPolicyCode::closed}, {HostEndpointPolicyCode::busy});
    }
    endpoints::RevisionInventory
    read_endpoint_catalog_revision(endpoints::RevisionQuery value) noexcept {
        return wait<endpoints::RevisionInventory>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_endpoint_catalog_revision(std::move(value)));
            },
            {settings::Code::unavailable, 0, "native model owner closed"},
            {settings::Code::busy, 0, "native model owner queue full"});
    }
    settings::EffortBatchResolution
    resolve_configured_effort_batch(settings::EffortBatchQuery value) noexcept {
        return wait<settings::EffortBatchResolution>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.resolve_configured_effort_batch(std::move(value)));
            },
            {{settings::Code::unavailable}, {}}, {{settings::Code::busy}, {}});
    }
    settings::EffortResolution resolve_configured_effort(settings::EffortQuery value) noexcept {
        return wait<settings::EffortResolution>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.resolve_configured_effort(std::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    HostCatalogueBindingReceipt read_catalogue_binding(HostCatalogueRouteQuery value) noexcept {
        return wait<HostCatalogueBindingReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_catalogue_binding(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueRouteReceipt select_catalogue_route(HostCatalogueRouteQuery value) noexcept {
        return wait<HostCatalogueRouteReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.select_catalogue_route(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueViewReceipt read_catalogue_view(HostCatalogueViewQuery value) noexcept {
        return wait<HostCatalogueViewReceipt>(
            [value](ModelHostState& state, auto done) { done(state.read_catalogue_view(value)); },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueReminderReceipt
    read_catalogue_reminder(HostCatalogueReminderQuery value) noexcept {
        return wait<HostCatalogueReminderReceipt>(
            [value](ModelHostState& state, auto done) {
                done(state.read_catalogue_reminder(value));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueCacheReceipt read_catalogue_cache_snapshot(HostCatalogueViewQuery value) noexcept {
        return wait<HostCatalogueCacheReceipt>(
            [value](ModelHostState& state, auto done) {
                done(state.read_catalogue_cache_snapshot(value));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueMetadataReceipt read_catalogue_metadata(HostCatalogueRouteQuery value) noexcept {
        return wait<HostCatalogueMetadataReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_catalogue_metadata(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    GenerationCallReceipt generation_call(GenerationCallCommand value) noexcept {
        return wait<GenerationCallReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.generation_call(std::move(value)));
            },
            {GenerationCallCode::closed}, {GenerationCallCode::capacity});
    }
    HostCatalogueSettingsReceipt
    capture_catalogue_settings(HostCatalogueSettingsQuery value) noexcept {
        return wait<HostCatalogueSettingsReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.capture_catalogue_settings(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueOutputReceipt read_catalogue_output(HostCatalogueOutputQuery value) noexcept {
        return wait<HostCatalogueOutputReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_catalogue_output(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueEffortReadReceipt read_catalogue_effort(HostCatalogueEffortRead value) noexcept {
        return wait<HostCatalogueEffortReadReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.read_catalogue_effort(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogueEffortReceipt write_catalogue_effort(HostCatalogueEffortCommit value) noexcept {
        return wait<HostCatalogueEffortReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.write_catalogue_effort(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogReplayReceipt catalog_replay_policy(HostCatalogReplayQuery value) noexcept {
        return wait<HostCatalogReplayReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.catalog_replay_policy(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostGenerationPolicyReceipt compile_catalog_policy(HostGenerationPolicyQuery value) noexcept {
        return wait<HostGenerationPolicyReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.compile_catalog_policy(std::move(value)));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostCatalogReceipt configure_catalog(HostCatalogUpdate value) noexcept {
        return wait<HostCatalogReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                state.configure_catalog(std::move(value), std::move(done));
            },
            {HostCatalogCode::closed}, {HostCatalogCode::busy});
    }
    HostPersistedCatalogueReceipt
    configure_persisted_catalogue(HostPersistedCatalogueQuery value) noexcept {
        return wait<HostPersistedCatalogueReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                state.configure_persisted_catalogue(std::move(value), std::move(done));
            },
            HostPersistedCatalogueReceipt(HostCatalogReceipt{HostCatalogCode::closed}),
            HostPersistedCatalogueReceipt(HostCatalogReceipt{HostCatalogCode::busy}));
    }
    HostSelectionReceipt prepare_selection(HostSelectionPrepare value) noexcept {
        return wait<HostSelectionReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                state.prepare_selection(std::move(value), std::move(done));
            },
            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    HostSelectionReceipt commit_selection(HostSelectionCommit value) noexcept {
        return wait<HostSelectionReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                state.commit_selection(std::move(value), std::move(done));
            },
            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    HostSelectionReceipt finish_selection(HostSelectionFinish value) noexcept {
        return wait<HostSelectionReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.finish_selection(std::move(value)));
            },
            {HostSelectionCode::closed}, {HostSelectionCode::busy});
    }
    settings::SelectionReceipt selection_settings(settings::SelectionCommand value) noexcept {
        return wait<settings::SelectionReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.selection_settings(std::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    settings::Reply apply_settings(settings::Command value) noexcept {
        return wait<settings::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.apply_settings(std::move(value)));
            },
            {settings::Code::unavailable}, {settings::Code::busy});
    }
    ::pal::native_v1::model::cache_configuration::Receipt
    cache_configuration(::pal::native_v1::model::cache_configuration::Command value) noexcept {
        using Receipt = ::pal::native_v1::model::cache_configuration::Receipt;
        return wait<Receipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.configure_cache(std::move(value)));
            },
            Receipt{{settings::Code::unavailable}}, Receipt{{settings::Code::busy}});
    }
    settings::SnapshotReceipt snapshot_settings(settings::SnapshotCommand value) noexcept {
        return wait<settings::SnapshotReceipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.snapshot_settings(std::move(value)));
            },
            {{settings::Code::unavailable}}, {{settings::Code::busy}});
    }
    HostTypedBindingPolicyReply typed_binding_policy(HostBindingPolicyQuery value) noexcept {
        return wait<HostTypedBindingPolicyReply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.typed_binding_policy(std::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    HostBindingPolicyReply binding_policy(HostBindingPolicyQuery value) noexcept {
        return wait<HostBindingPolicyReply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.binding_policy(std::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    HostCacheLifetimeReply cache_lifetime(HostCacheLifetimeQuery value) noexcept {
        return wait<HostCacheLifetimeReply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.cache_lifetime(std::move(value)));
            },
            {{RegistryCode::closed}}, {{RegistryCode::capacity}});
    }
    anchor::Reply cache_anchor(anchor::Query value) noexcept {
        return wait<anchor::Reply>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.cache_anchor(std::move(value)));
            },
            host_failure(FailureKind::closed, Extent::not_submitted),
            host_failure(FailureKind::unavailable, Extent::not_submitted));
    }
    reminder::Receipt cache_reminder(reminder::Command value) noexcept {
        return wait<reminder::Receipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.cache_reminder(std::move(value)));
            },
            {reminder::Code::closed}, {reminder::Code::capacity});
    }
    keepalive::Receipt keepalive_account(keepalive::Command value) noexcept {
        return wait<keepalive::Receipt>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.keepalive_account(std::move(value)));
            },
            {keepalive::Code::closed}, {keepalive::Code::capacity});
    }
    RegistryJoin shutdown() noexcept {
        if (native_operations_used_.load(std::memory_order_acquire) && !on_consumer())
            return {{RegistryCode::wrong_owner}};
        auto joined =
            wait<RegistryJoin>([](ModelHostState& state, auto done) { done(state.shutdown()); },
                               {{RegistryCode::closed}}, {{RegistryCode::capacity}});
        if (joined && on_consumer() &&
            std::ranges::any_of(native_operations_, [](auto const& channel) {
                return channel && channel->pending_receipt();
            }))
            return {{RegistryCode::bound_with_work}};
        return joined;
    }
#define HOST_OPERATION(Name, Argument, Result, FailureExtent)                                      \
    Result Name(Argument value) noexcept {                                                         \
        return wait<Result>(                                                                       \
            [value = std::move(value)](ModelHostState& state, auto done) mutable {                 \
                state.Name(std::move(value), std::move(done));                                     \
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
            if (polls_.read([this](PollIndex const& values) { return values.size() >= capacity_; }))
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll capacity");
            auto channel = std::unique_ptr<AsyncObservation>(new (std::nothrow) AsyncObservation());
            if (!channel)
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll allocation");
            auto poll_opened = channel->opened();
            if (!poll_opened.status)
                return host_failure(FailureKind::unavailable, Extent::not_submitted,
                                    "native poll descriptor initialization: " +
                                        std::to_string(poll_opened.status.system));
            poll_fd = poll_opened.fd;
            staged.emplace(0, std::move(channel));
        }
        auto result = wait<Result>(
            [value = std::move(value), function = std::move(function)](ModelHostState& state,
                                                                       auto done) mutable {
                if constexpr (requires {
                                  value.catalog;
                                  value.input.endpoint;
                              }) {
                    if (!state.catalog_current(value.catalog, value.input.endpoint)) {
                        done(
                            Result(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "stale retained endpoint catalogue generation")));
                        return;
                    }
                }
                function(state, std::move(value), std::move(done));
            },
            Result(host_failure(FailureKind::closed)),
            Result(host_failure(FailureKind::unavailable)));
        if (!staged.empty()) {
            if (auto* opened = std::get_if<HostOpened>(&result)) {
                opened->poll_fd = poll_fd;
                auto number = opened->id.value;
                auto node = staged.extract(0);
                node.key() = number;
                polls_.write([node = std::move(node)](PollIndex& values) mutable {
                    if (!values.insert(std::move(node)).inserted)
                        host_invariant("native model poll identity reused");
                });
            }
        }
        return result;
    }
    HostGenerationSettlement finish_catalogue_generation(HostRecoveryProgramStart value) noexcept {
        return wait<HostGenerationSettlement>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.finish_catalogue_generation(std::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostRecoveryProgramStarted start_recovery_program(HostRecoveryProgramStart value) noexcept {
        return wait<HostRecoveryProgramStarted>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.start_recovery_program(std::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostRecoveryProgramStarted abort_recovery_program(HostNumber value) noexcept {
        return wait<HostRecoveryProgramStarted>(
            [value](ModelHostState& state, auto done) {
                done(state.abort_recovery_program(value));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable), true);
    }
    HostRecoveryProgramResult advance_recovery_program(HostRecoveryProgramAdvance value) noexcept {
        return open_stream<HostRecoveryProgramResult>(
            std::move(value),
            [](ModelHostState& state, HostRecoveryProgramAdvance input, auto done) {
                state.advance_recovery_program(std::move(input), std::move(done));
            });
    }
    HostRecoveryBudgetOpening prepare_recovery_budget(HostRecoveryBudgetProbe value) noexcept {
        return open_stream<HostRecoveryBudgetOpening>(
            std::move(value), [](ModelHostState& state, HostRecoveryBudgetProbe input, auto done) {
                state.prepare_recovery_budget(std::move(input), std::move(done));
            });
    }
    recovery::BudgetResult finish_recovery_budget(HostRecoveryBudgetFinish value) noexcept {
        return wait<recovery::BudgetResult>(
            [value = std::move(value)](ModelHostState& state, auto done) mutable {
                done(state.finish_recovery_budget(std::move(value)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    HostGenerateResult generate_recovery(HostRecoveryGenerate value) noexcept {
        return open_stream<HostGenerateResult>(
            std::move(value), [](ModelHostState& state, HostRecoveryGenerate input, auto done) {
                state.generate_recovery(std::move(input), std::move(done));
            });
    }
    HostGenerateResult generate(HostGenerate value) noexcept {
        return open_stream<HostGenerateResult>(
            std::move(value), [](ModelHostState& state, HostGenerate input, auto done) {
                state.generate(std::move(input), std::move(done));
            });
    }
    HostGenerateResult prepare_keepalive(HostKeepaliveOpen value) noexcept {
        return open_stream<HostGenerateResult>(
            std::move(value), [](ModelHostState& state, HostKeepaliveOpen input, auto done) {
                state.prepare_keepalive(std::move(input), std::move(done));
            });
    }

  private:
    template <class Input>
    static std::optional<Failure> bind_measured_opening(GenerateOpening& opening,
                                                        Input& input) noexcept {
        if (!opening.seed.right || opening.seed.endpoint != opening.mount.endpoint() ||
            !opening.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "retained request binding mismatch");
        if (!valid_measured_prefix(opening.projection, opening.left, opening.seed.active_input))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid retained request prefix");
        input.input = {std::move(opening.seed.endpoint), {}, opening.timeout_ms};
        input.mount.emplace(std::move(opening.mount));
        input.poll = opening.poll;
        input.left = std::move(opening.left);
        input.catalog = std::move(opening.seed.catalog);
        return {};
    }
    template <class Result, class Input, class Start, class Done>
    static void project_measured_on_lane(ModelHostState& state, ir::RequestRef right,
                                         CountProjection projection, Input args, Start start,
                                         Done done) {
        auto wire = project_measured_input(std::move(right), std::move(projection));
        if (auto* error = std::get_if<Failure>(&wire)) {
            done(Result(std::move(*error)));
            return;
        }
        start(state, std::move(args), std::move(done), std::move(std::get<ir::RequestRef>(wire)));
    }
    template <class Result, class Input, class Start>
    Result open_measured(GenerateOpening opening, Input input, Start start) noexcept {
        if (auto failure = bind_measured_opening(opening, input))
            return std::move(*failure);
        return open_stream<Result>(
            std::move(input),
            [right = std::move(opening.seed.right), projection = std::move(opening.projection),
             start](ModelHostState& state, Input args, auto done) mutable {
                project_measured_on_lane<Result>(state, std::move(right), std::move(projection),
                                                 std::move(args), start, std::move(done));
            });
    }
    static HostGenerate retained_generate_arguments(RetainedGenerate& value) noexcept {
        return {{},
                std::move(value.response_id),
                value.stream,
                {},
                {},
                false,
                {},
                std::move(value.cache_scope),
                std::move(value.context),
                value.retry,
                std::move(value.recovery),
                value.opening.seed.recovery};
    }
    static constexpr auto start_retained_generation = [](ModelHostState& state, HostGenerate input,
                                                         auto done, ir::RequestRef right) {
        state.generate_retained_with_call(std::move(input), std::move(done), std::move(right));
    };
    template <class Done>
    static void
    generate_retained_on_lane(ModelHostState& state, RetainedGenerate value, Done done,
                              GenerationAccounting accounting = GenerationAccounting::none,
                              bool prompt_debug = false, std::string human_turn = {}) {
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
        auto input = retained_generate_arguments(value);
        input.accounting = accounting;
        auto reminder_estimate =
            accounting == GenerationAccounting::human
                ? std::optional<std::uint64_t>(value.opening.seed.compact_facts.estimate)
                : std::nullopt;
        if (auto failure = bind_measured_opening(value.opening, input)) {
            done(HostGenerateResult(std::move(*failure)));
            return;
        }
        if (!state.catalog_current(input.catalog, input.input.endpoint)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "stale retained endpoint catalogue generation")));
            return;
        }
        project_measured_on_lane<HostGenerateResult>(
            state, std::move(value.opening.seed.right), std::move(value.opening.projection),
            std::move(input),
            [prompt_debug, reminder_estimate, human_turn = std::move(human_turn),
             hot = std::move(value.opening.seed.hot_compact)](ModelHostState& state,
                                                              HostGenerate request, auto complete,
                                                              ir::RequestRef right) mutable {
                auto error = prompt_debug ? human_debug::request(right, request.response_id)
                                          : PromptDebugCode::not_requested;
                state.generate_retained_with_call(
                    std::move(request),
                    [error, complete = std::move(complete)](HostGenerateResult result) mutable {
                        if (auto* opened = std::get_if<HostOpened>(&result))
                            opened->debug_failure = error;
                        complete(std::move(result));
                    },
                    std::move(right), reminder_estimate, std::move(human_turn), std::move(hot));
            },
            std::move(done));
    }

    template <class Done>
    static void generate_human_on_lane(ModelHostState& state, BoundHumanGenerate value, Done done) {
        auto const& seed = value.input.opening.seed;
        const bool conversation_tools = value.kind == HumanGenerateKind::ordinary ||
                                        value.kind == HumanGenerateKind::side_question ||
                                        value.kind == HumanGenerateKind::semantic_compact;
        const bool valid_tools = valid_human_tools(seed.right, conversation_tools);
        if (!seed.catalog ||
            bool(seed.semantic_prefix) != (value.kind == HumanGenerateKind::semantic_compact) ||
            seed.opaque_prefix || seed.opaque_successor ||
            (seed.semantic_handoff && !seed.semantic_prefix) || !seed.right || !valid_tools) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid human accounting route")));
            return;
        }
        auto purpose = GenerationPurpose::conversation;
        if (value.kind == HumanGenerateKind::side_question) {
            if (seed.right->logical_scope_id.empty() ||
                seed.right->logical_scope_id == "pal:resident") {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "side-question scope is not isolated")));
                return;
            }
            purpose = GenerationPurpose::side_question;
        } else if (value.kind == HumanGenerateKind::isolated_text) {
            if (seed.right->logical_scope_id.empty() ||
                seed.right->logical_scope_id == "pal:resident" || value.prompt_debug ||
                value.input.stream || value.input.opening.poll || seed.hot_compact ||
                seed.semantic_handoff) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "invalid isolated text generation")));
                return;
            }
            purpose = GenerationPurpose::isolated_text;
        } else if (value.kind == HumanGenerateKind::tool_transform) {
            if (!seed.right->logical_scope_id.starts_with("transform:") || value.prompt_debug ||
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
        generate_bound_on_lane(state, std::move(value.input), std::move(done),
                               GenerationAccounting::human, purpose, value.prompt_debug,
                               std::move(value.cache_turn), std::move(value.sealed_round_through));
    }
    template <class Done>
    static void generate_bound_on_lane(ModelHostState& state, BoundRetainedGenerate value,
                                       Done done,
                                       GenerationAccounting accounting = GenerationAccounting::none,
                                       GenerationPurpose purpose = GenerationPurpose::conversation,
                                       bool prompt_debug = false, std::string human_turn = {},
                                       std::string sealed_round_through = {}) {
        auto& opening = value.opening;
        if (opening.seed.hot_compact &&
            (accounting != GenerationAccounting::human ||
             purpose != GenerationPurpose::semantic_compaction || !opening.seed.semantic_prefix ||
             !opening.seed.catalog || opening.seed.semantic_handoff || value.stream ||
             opening.poll ||
             state.check_hot_compact(*opening.seed.hot_compact, *opening.seed.catalog) !=
                 budget::PaidHotCompactCheck::ok)) {
            done(HostGenerateResult(
                host_failure(FailureKind::closed, Extent::not_submitted,
                             "native paid compact measured deadline unavailable")));
            return;
        }
        if (opening.seed.opaque_prefix || opening.seed.opaque_successor ||
            (opening.seed.semantic_handoff && !opening.seed.semantic_prefix)) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "invalid compact seed generation authority")));
            return;
        }
        if (!opening.seed.catalog || opening.seed.catalog->endpoint != opening.seed.endpoint) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "missing committed endpoint binding")));
            return;
        }
        if (opening.seed.semantic_prefix) {
            auto route = state.compact_route(*opening.seed.catalog);
            auto selected =
                state.select_catalogue_route({opening.seed.catalog->generation, {}, false});
            auto handoff =
                opening.seed.semantic_handoff &&
                state.valid_handoff(*opening.seed.catalog, *opening.seed.semantic_handoff);
            if (!route ||
                (route->mode != HostCompactMode::semantic_checkpoint && !handoff &&
                 !opening.seed.hot_compact) ||
                (opening.seed.semantic_handoff && !handoff) ||
                selected.code != HostCatalogCode::ok ||
                selected.endpoint != std::optional<std::string>(opening.seed.endpoint) ||
                opening.projection.detached != opening.seed.semantic_prefix ||
                !opening.seed.right ||
                !valid_semantic_compact_tools(opening.seed.right->tools,
                                              opening.seed.right->policy.tool_choice)) {
                done(HostGenerateResult(host_failure(FailureKind::invalid_request,
                                                     Extent::not_submitted,
                                                     "semantic compact binding changed")));
                return;
            }
        }
        auto mount = state.bound_mount(*opening.seed.catalog);
        if (!mount) {
            done(
                HostGenerateResult(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "committed endpoint binding unavailable")));
            return;
        }
        generate_retained_on_lane(state,
                                  {{std::move(opening.seed),
                                    std::move(opening.projection),
                                    MountRequest(std::move(*mount)),
                                    {},
                                    opening.timeout_ms,
                                    opening.poll},
                                   std::move(value.response_id),
                                   value.stream,
                                   {},
                                   {purpose, {}, std::move(sealed_round_through)}},
                                  std::move(done), accounting, prompt_debug, std::move(human_turn));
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
        auto input = retained_generate_arguments(value);
        return open_measured<HostGenerateResult>(std::move(value.opening), std::move(input),
                                                 start_retained_generation);
    }
    HostAuxResult prepare_retained_aux(RetainedAux value) noexcept {
        if (value.opening.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter auxiliary route");
        if (value.kind == AuxKind::describe_compact)
            value.opening.poll = false;
        return open_measured<HostAuxResult>(
            std::move(value.opening),
            HostAux{{}, value.kind, value.mode, value.target, {}, false, {}},
            [](ModelHostState& state, HostAux input, auto done, ir::RequestRef right) {
                state.prepare_aux(std::move(input), std::move(done), {}, std::move(right));
            });
    }
    HostAuxResult prepare_aux(HostAux value) noexcept {
        if (value.kind == AuxKind::describe_compact)
            value.poll = false;
        return open_stream<HostAuxResult>(std::move(value),
                                          [](ModelHostState& state, HostAux input, auto done) {
                                              state.prepare_aux(std::move(input), std::move(done));
                                          });
    }
    HostBudgetOpening prepare_budget_count(HostBudgetCount input) noexcept {
        auto& request = input.request;
        if (request.kind != AuxKind::count || request.mode != CountMode::generation ||
            request.target)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "budget count requires generation input");
        return open_count(std::move(request), input.terms);
    }
    HostBudgetOpening open_retained_count(RetainedCount input) noexcept {
        auto terms = input.seed.terms;
        return open_measured_count(std::move(input), CountMode::generation, terms);
    }
    CompactStarted begin_compact(CompactStart input) noexcept {
        if (input.seed.opaque_prefix || input.seed.opaque_successor)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "native opaque attempt requires catalogue preparation");
        return wait<CompactStarted>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                done(state.begin_compact(std::move(input)));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    compact::Step control_compact(compact::Control input) noexcept {
        compact::Step refused{compact::Action::refused, 0, "native compact owner unavailable"};
        return wait<compact::Step>(
            [input](ModelHostState& state, auto done) {
                if (state.compact_program_owned(input.attempt))
                    done(compact::Step{compact::Action::refused, 0, "compact program owns effect"});
                else
                    done(state.control_compact(input));
            },
            refused, refused);
    }
    compact::CatalogueCompleted finalize_catalogue_compact(HostNumber input) noexcept {
        return wait<compact::CatalogueCompleted>(
            [input](ModelHostState& state, auto done) {
                if (state.compact_program_owned({input.value}))
                    done(compact::CatalogueCompleted(
                        compact::Step{compact::Action::refused, 0,
                                      "Compact admission received an out-of-order receipt"}));
                else
                    done(state.finalize_catalogue_compact(input));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    compact::ReplayCompleted complete_compact_replay(compact::CompleteReplay input) noexcept {
        return wait<compact::ReplayCompleted>(
            [input](ModelHostState& state, auto done) {
                if (state.compact_program_owned(input.attempt))
                    done(compact::ReplayCompleted(compact::Step{
                        compact::Action::refused, 0, "compact program owns completion"}));
                else
                    done(state.complete_compact_replay(input));
            },
            host_failure(FailureKind::closed), host_failure(FailureKind::unavailable));
    }
    compact::FailureDisposition finish_compact(compact::Finish input) noexcept {
        return wait<compact::FailureDisposition>(
            [input](ModelHostState& state, auto done) { done(state.finish_compact(input)); },
            compact::FailureDisposition::invalid, compact::FailureDisposition::invalid);
    }
    CompactProgramResult advance_compact_program(CompactProgramAdvance input) noexcept {
        return open_stream<CompactProgramResult>(
            std::move(input), [](ModelHostState& state, CompactProgramAdvance args, auto done) {
                state.advance_compact_program(std::move(args), std::move(done));
            });
    }
    HostAuxResult describe_owned_compact_pair(OwnedCompactPair input) noexcept {
        return wait<HostAuxResult>(
            [input = std::move(input)](ModelHostState& state, auto done) mutable {
                if (state.compact_program_owned(input.attempt))
                    done(HostAuxResult(host_failure(FailureKind::invalid_request,
                                                    Extent::not_submitted,
                                                    "compact program owns descriptions")));
                else
                    state.describe_owned_compact_pair(std::move(input), std::move(done));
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
            std::move(input.opening),
            HostAux{{},
                    describe ? AuxKind::describe_compact : AuxKind::compact,
                    CountMode::generation,
                    0,
                    {},
                    false,
                    {}},
            [attempt = input.attempt, operation, seed = std::move(seed)](
                ModelHostState& state, HostAux args, auto done, ir::RequestRef right) mutable {
                if (state.compact_program_owned(attempt))
                    done(HostAuxResult(host_failure(FailureKind::invalid_request,
                                                    Extent::not_submitted,
                                                    "compact program owns submission")));
                else
                    state.prepare_owned_compact(std::move(args), attempt, operation,
                                                std::move(seed), std::move(right), std::move(done));
            });
    }
    HostBudgetOpening open_compact_count(CompactCountOpening input) noexcept {
        auto stage = input.stage;
        auto& opening = input.opening;
        if (!opening.seed.right || opening.seed.endpoint != opening.mount.endpoint() ||
            !opening.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "retained request binding mismatch");
        if (!valid_measured_prefix(opening.projection, opening.left, opening.seed.active_input))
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
                     std::move(opening.mount),
                     poll,
                     std::move(opening.left),
                     opening.seed.catalog};
        return open_stream<HostBudgetOpening>(
            std::move(args), [seed = std::move(opening.seed),
                              projection = std::move(opening.projection), attempt = input.attempt,
                              stage](ModelHostState& state, HostAux args, auto done) mutable {
                if (state.compact_program_owned(attempt))
                    done(HostBudgetOpening(host_failure(FailureKind::invalid_request,
                                                        Extent::not_submitted,
                                                        "compact program owns count")));
                else
                    state.prepare_compact_count(std::move(args), attempt, stage, std::move(seed),
                                                std::move(projection), std::move(done));
            });
    }
    OwnedSuccessorResult open_catalogue_successor(CatalogueSuccessorOpening input) noexcept {
        if (!input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native successor preparation");
        return open_stream<OwnedSuccessorResult>(
            std::move(input), [](ModelHostState& state, CatalogueSuccessorOpening args, auto done) {
                if (state.compact_program_owned(args.attempt))
                    done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                           Extent::not_submitted,
                                                           "compact program owns successor")));
                else
                    state.prepare_catalogue_successor(std::move(args), std::move(done));
            });
    }
    OwnedSuccessorResult open_owned_successor(OwnedSuccessorOpening input) noexcept {
        if (input.limits.verify || !input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid native successor preparation");
        return open_stream<OwnedSuccessorResult>(
            std::move(input), [](ModelHostState& state, OwnedSuccessorOpening args, auto done) {
                if (state.compact_program_owned(args.attempt))
                    done(OwnedSuccessorResult(host_failure(FailureKind::invalid_request,
                                                           Extent::not_submitted,
                                                           "compact program owns successor")));
                else
                    state.prepare_owned_successor(std::move(args), std::move(done));
            });
    }
    HostBudgetOpening open_source_price(GenerateOpening input) noexcept {
        if (input.seed.hot_compact)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "paid semantic compact cannot enter source count");
        auto price = input.seed.source_price;
        return open_measured_count(std::move(input), CountMode::compact_source, price);
    }

  private:
    template <class Done>
    static void open_bound_count_on_lane(ModelHostState& state, BoundRetainedCount input,
                                         Done done) {
        auto& seed = input.seed;
        if (!seed.catalog || !seed.right || seed.catalog->endpoint != seed.endpoint ||
            seed.generation_call || !input.timeout_ms ||
            !state.catalog_current(seed.catalog, seed.endpoint) ||
            !valid_measured_prefix(input.projection, {}, seed.active_input) ||
            (seed.right->policy.tool_choice != "none" &&
             seed.right->policy.tool_choice != "auto")) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native ordinary count binding changed")));
            return;
        }
        auto mount = state.bound_mount(*seed.catalog);
        if (!mount) {
            done(HostBudgetOpening(host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                                "native ordinary count route unavailable")));
            return;
        }
        auto wire = project_measured_input(seed.right, std::move(input.projection));
        if (auto* failure = std::get_if<Failure>(&wire)) {
            done(HostBudgetOpening(std::move(*failure)));
            return;
        }
        HostAux args{{seed.endpoint, {}, input.timeout_ms},
                     AuxKind::count,
                     CountMode::generation,
                     0,
                     MountRequest(std::move(*mount)),
                     false,
                     {},
                     seed.catalog};
        state.prepare_retained_scored_count(std::move(args), seed.terms,
                                            std::move(std::get<ir::RequestRef>(wire)),
                                            std::move(seed.right), std::move(done));
    }
    template <class Opening>
    HostBudgetOpening open_measured_count(Opening input, CountMode mode,
                                          HostCountPolicy terms) noexcept {
        if (!input.seed.right || input.seed.endpoint != input.mount.endpoint() || !input.timeout_ms)
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "retained count binding mismatch");
        if (!valid_measured_prefix(input.projection, input.left, input.seed.active_input))
            return host_failure(FailureKind::invalid_request, Extent::not_submitted,
                                "invalid retained count prefix binding");
        HostAux args{{std::move(input.seed.endpoint), {}, input.timeout_ms},
                     AuxKind::count,
                     mode,
                     0,
                     std::move(input.mount),
                     input.poll,
                     std::move(input.left),
                     std::move(input.seed.catalog)};
        if constexpr (requires { input.seed.generation_call; })
            args.generation_count_call = {input.seed.generation_call};
        return open_count(std::move(args), terms, std::move(input.seed.right),
                          std::move(input.projection));
    }

    HostBudgetOpening open_count(HostAux request, HostCountPolicy terms,
                                 ir::RequestRef retained = {},
                                 CountProjection projection = {}) noexcept {
        return open_stream<HostBudgetOpening>(
            std::move(request),
            [terms, retained = std::move(retained), projection = std::move(projection)](
                ModelHostState& state, HostAux args, auto done) mutable {
                auto original = retained;
                if (retained) {
                    auto wire = project_measured_input(std::move(retained), std::move(projection));
                    if (auto* failure = std::get_if<Failure>(&wire)) {
                        done(HostBudgetOpening(std::move(*failure)));
                        return;
                    }
                    retained = std::move(std::get<ir::RequestRef>(wire));
                }
                state.prepare_retained_scored_count(std::move(args), terms, std::move(retained),
                                                    std::move(original), std::move(done));
            });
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
