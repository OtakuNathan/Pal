#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/transfer.hpp"
#include "model_projection.hpp"
#include "epoch.hpp"
#include "../include/pal_native/static_flow.hpp"

namespace pal::native_v1::prompt {
// Read-only side projection. Holds immutable semantic L and a separately
// sealed R, never an active history record, mutable table borrow or write authority.
class TransientProjection {
    // Both views derive their active suffix from one pin. An append publishes
    // only after sealing succeeds, so count and generation cannot diverge.
    model::HostGenerationPolicyQuery policy_;
    model::budget::Surface surface_;
    model::budget::Limits limits_;
    ir::StableBatchList leading_;
    ir::ToolBatch tools_;
    ir::FrozenInput prefix_;
    flux_foundry::inplace_t<ir::ActiveInput> active_;
    bool require_active_;
    std::optional<std::uint64_t> captured_owner_{};
    TransientProjection(model::HostGenerationPolicyQuery policy, model::budget::Surface surface,
                        model::budget::Limits limits, ir::StableBatchList leading,
                        ir::ToolBatch tools, ir::FrozenInput prefix, ir::ActiveInput active,
                        bool require_active)
        : policy_(transfer::move(policy)), surface_(transfer::move(surface)), limits_(limits),
          leading_(transfer::move(leading)), tools_(transfer::move(tools)),
          prefix_(transfer::move(prefix)), active_(transfer::move(active)),
          require_active_(require_active) {}

  public:
    using Result = std::variant<TransientProjection, history::TableOutcome, EpochFailure>;
    // A side question sees the same tool surface and sealed suffix as
    // its parent turn. Idle questions have neither.
    struct TurnView {
        ir::ToolBatch tools;
        ir::ActiveInput sealed_round;
    };
    struct Question {
        std::string id;
        std::string body;
    };
    [[nodiscard]] static Result
    capture(history::TurnTable* table, history::CutAuthority const* cut, EpochObservation expected,
            std::vector<EpochContribution> authors, std::string message, std::string question,
            model::HostGenerationPolicyQuery policy, model::budget::Surface surface,
            model::budget::Limits limits) {
        return capture(table, cut, transfer::move(expected), transfer::move(authors),
                       Question{transfer::move(message), transfer::move(question)},
                       transfer::move(policy), transfer::move(surface), limits, TurnView{});
    }
    [[nodiscard]] static Result capture(history::TurnTable* table, history::CutAuthority const* cut,
                                        EpochObservation expected,
                                        std::vector<EpochContribution> authors, Question question,
                                        model::HostGenerationPolicyQuery policy,
                                        model::budget::Surface surface,
                                        model::budget::Limits limits, TurnView turn) {
        auto observed = observe_epoch(table, cut);
        if (std::holds_alternative<EpochFailure>(observed))
            return std::get<EpochFailure>(transfer::move(observed));
        auto epoch = std::get<EpochObservation>(transfer::move(observed));
        if (!expected.same(&epoch))
            return history::TableOutcome{history::TableCode::stale, "side-question epoch changed"};
        std::optional<ir::MessageBatch> fixed;
        if (epoch.cold()) {
            auto candidate = prepare_fixed_epoch(epoch.epoch, transfer::move(authors));
            if (std::holds_alternative<EpochFailure>(candidate))
                return std::get<EpochFailure>(transfer::move(candidate));
            fixed.emplace(std::get<ir::MessageBatch>(transfer::move(candidate)));
        } else {
            auto pinned = table->preamble_batch(epoch.epoch, epoch.preamble);
            if (!pinned.outcome)
                return pinned.outcome;
            fixed.emplace(transfer::move(pinned).wire);
        }
        if (!*fixed || !valid_fixed_epoch(&*fixed))
            return history::TableOutcome{history::TableCode::schema,
                                         "invalid side-question preamble"};
        auto projected = project_closed_continuity(
            table, cut, history::TurnTable::ClosedContinuityView::borrowed_ordinary);
        if (std::holds_alternative<history::TableOutcome>(projected))
            return std::get<history::TableOutcome>(transfer::move(projected));
        if (std::holds_alternative<EpochFailure>(projected))
            return std::get<EpochFailure>(transfer::move(projected));
        auto closed = std::get<ClosedContinuity>(transfer::move(projected));
        std::vector<ir::MessageBatch> leading{*transfer::move(fixed)};
        if (closed.seed)
            leading.push_back(std::exchange(closed.seed, {}));
        // Side instructions belong in R so the shared preamble stays identical.
        ir::Message user;
        user.role = ir::Role::user;
        user.message_id.assign(std::exchange(question.id, {}));
        user.semantic_kind.assign("user_request");
        user.prompt_region = ir::Region::active_input;
        user.parts.emplace_back(ir::Text{
            "This is a one-shot side question, not a continuing conversation. Prefer answering directly from the available context. "
            "Only these read-only tools may be used when available: search_tools, man_tool, read_file and read_result_snapshot. "
            "Discovery may list other tools, but call_tool is unavailable even for reads. Do not modify files, configuration or runtime state, send messages, or perform any other operation with write side effects. "
            "If a change is needed, explain the recommendation and leave execution to the main conversation.\n\nUser question:\n" +
            question.body});
        return assemble(transfer::move(user),
                        ir::StableBatchList(transfer::move(leading), transfer::move(closed).series),
                        transfer::move(policy), transfer::move(surface), limits, true,
                        std::exchange(turn.tools, {}), std::exchange(turn.sealed_round, {}));
    }
    [[nodiscard]] static Result transform(std::string scope, std::string instruction,
                                          std::string source, std::uint64_t output_tokens,
                                          double temperature,
                                          model::HostGenerationPolicyQuery policy,
                                          model::budget::Limits limits) {
        model::HostGenerationPolicyQuery selected{std::exchange(policy.endpoint, {}),
                                                  std::exchange(policy.digest, {}),
                                                  policy.generation,
                                                  {output_tokens,
                                                   {},
                                                   {},
                                                   {},
                                                   ir::ThinkingSelection::configured,
                                                   {model::policy::Configured::unresolved, {}}},
                                                  policy.authorized_output_ceiling,
                                                  false,
                                                  std::exchange(policy.timestamp, {}),
                                                  policy.effort_updates};
        return text(transfer::move(scope), transfer::move(instruction), transfer::move(source),
                    temperature, transfer::move(selected), limits, true);
    }
    [[nodiscard]] static Result isolated(std::string scope, std::string instruction,
                                         std::string source, std::uint64_t owner,
                                         model::HostGenerationPolicyQuery policy,
                                         model::budget::Limits limits) {
        auto result = text(transfer::move(scope), transfer::move(instruction),
                           transfer::move(source), 0.0, transfer::move(policy), limits, false);
        if (auto* projection = std::get_if<TransientProjection>(&result))
            projection->captured_owner_.emplace(owner);
        return result;
    }

  private:
    static Result text(std::string scope, std::string instruction, std::string source,
                       double temperature, model::HostGenerationPolicyQuery policy,
                       model::budget::Limits limits, bool require_active) {
        ir::Message system;
        system.role = ir::Role::system;
        system.prompt_region = ir::Region::stable_system;
        system.message_id.assign(scope + ":system");
        system.parts.emplace_back(ir::Text{transfer::move(instruction)});
        auto fixed = ir::NativeValues::seal_messages({transfer::move(system)});
        if (!std::holds_alternative<ir::MessageBatch>(fixed))
            return history::TableOutcome{history::TableCode::schema,
                                         "isolated instruction refused"};
        ir::Message user;
        user.message_id.assign(scope + ":source");
        user.prompt_region = ir::Region::active_input;
        user.semantic_kind.assign("user_request");
        user.parts.emplace_back(ir::Text{transfer::move(source)});
        model::budget::Surface surface{};
        surface.logical_scope_id.assign(transfer::move(scope));
        surface.policy.tool_choice.assign("none");
        surface.policy.temperature.emplace(temperature);
        return assemble(transfer::move(user),
                        ir::StableBatchList{std::get<ir::MessageBatch>(transfer::move(fixed))},
                        transfer::move(policy), transfer::move(surface), limits, require_active, {},
                        {});
    }

  private:
    static Result assemble(ir::Message user, ir::StableBatchList stable,
                           model::HostGenerationPolicyQuery policy, model::budget::Surface surface,
                           model::budget::Limits limits, bool require_active, ir::ToolBatch tools,
                           ir::ActiveInput sealed_round) {
        std::optional<ir::FrozenInput> prefix;
        if (sealed_round) {
            std::vector<ir::MessageSlice> ranges;
            ranges.reserve(stable.size());
            for (std::size_t i = 0; i < stable.size(); ++i) {
                auto batch = stable[i];
                auto range = ir::MessageSlice::select(batch, 0, batch->size());
                if (std::holds_alternative<ir::Error>(range))
                    return history::TableOutcome{
                        history::TableCode::schema,
                        std::get<ir::Error>(transfer::move(range)).diagnostic};
                if (!batch->empty())
                    ranges.push_back(std::get<ir::MessageSlice>(transfer::move(range)));
            }
            auto closed = ir::NativeValues::seal_input(transfer::move(ranges));
            if (std::holds_alternative<ir::Error>(closed))
                return history::TableOutcome{
                    history::TableCode::schema,
                    std::get<ir::Error>(transfer::move(closed)).diagnostic};
            auto combined =
                ir::NativeValues::append_active(std::get<ir::FrozenInput>(closed), sealed_round);
            if (std::holds_alternative<ir::Error>(combined))
                return history::TableOutcome{
                    history::TableCode::schema,
                    std::get<ir::Error>(transfer::move(combined)).diagnostic};
            prefix.emplace(std::get<ir::FrozenInput>(transfer::move(combined)));
        }
        auto sealed = ir::NativeValues::seal_messages({transfer::move(user)});
        if (std::holds_alternative<ir::Error>(sealed))
            return history::TableOutcome{history::TableCode::schema,
                                         "side-question message refused"};
        auto frozen = ir::NativeValues::compose_input(
            {{std::get<ir::MessageBatch>(transfer::move(sealed)), 0, 1, ir::Region::active_input}});
        if (!std::holds_alternative<ir::FrozenInput>(frozen))
            return history::TableOutcome{history::TableCode::schema, "side-question input refused"};
        auto active =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(transfer::move(frozen)));
        if (!std::holds_alternative<ir::ActiveInput>(active))
            return history::TableOutcome{history::TableCode::schema,
                                         "side-question active input refused"};
        auto right = std::get<ir::ActiveInput>(transfer::move(active));

        auto leading = prefix ? ir::StableBatchList{} : transfer::move(stable);
        return TransientProjection(transfer::move(policy), transfer::move(surface), limits,
                                   transfer::move(leading), transfer::move(tools),
                                   transfer::move(prefix).value_or(ir::FrozenInput{}),
                                   transfer::move(right), require_active);
    }

  public:
    [[nodiscard]] bool has_tools() const noexcept {
        return bool(tools_);
    }
    // Re-measure the exact same L and tool batch with a privately extended R.
    [[nodiscard]] bool append_round(ir::Message assistant,
                                    std::vector<ir::AuthoredToolResult> results) {
        std::vector<ir::Message> messages;
        assistant.prompt_region = ir::Region::active_input;
        messages.push_back(transfer::move(assistant));
        for (auto result : transfer::Drain{transfer::move(results)}) {
            auto decoded = ir::decode_authored_tool_result(transfer::move(result));
            if (!std::holds_alternative<ir::ToolResult>(decoded))
                return false;
            ir::Message message;
            message.role = ir::Role::tool;
            message.message_id.assign(messages.front().message_id + "-result-" +
                                      std::to_string(messages.size()));
            message.semantic_kind.assign("tool_result");
            message.prompt_region = ir::Region::active_input;
            message.parts.emplace_back(std::get<ir::ToolResult>(transfer::move(decoded)));
            messages.push_back(transfer::move(message));
        }
        const auto count = messages.size();
        auto sealed = ir::NativeValues::seal_messages(transfer::move(messages));
        if (!std::holds_alternative<ir::MessageBatch>(sealed))
            return false;
        auto frozen =
            ir::NativeValues::compose_input({{std::get<ir::MessageBatch>(transfer::move(sealed)), 0,
                                              count, ir::Region::active_input}});
        if (!std::holds_alternative<ir::FrozenInput>(frozen))
            return false;
        auto active =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(transfer::move(frozen)));
        if (!std::holds_alternative<ir::ActiveInput>(active))
            return false;
        auto joined = ir::NativeValues::join_active_input(
            active_.get(), std::get<ir::ActiveInput>(transfer::move(active)));
        if (!std::holds_alternative<ir::ActiveInput>(joined))
            return false;
        active_.emplace(std::get<ir::ActiveInput>(transfer::move(joined)));
        return true;
    }
    [[nodiscard]] model::HostCataloguePreparation preparation() const {
        model::budget::Input budget{
            .key = {policy_.endpoint, surface_.logical_scope_id},
            .boundary = model::budget::BoundaryProfile{policy_.generation, policy_.digest},
            .preamble = "[]",
            .stable = leading_,
            .right = "",
            .frozen_tools = tools_,
            .frozen_input = prefix_,
            .surface = surface_,
            .active_input = active_.get()};
        model::HostCataloguePreparation preparation{
            policy_, {transfer::move(budget), limits_}, false, true, true, true};
        preparation.require_active_route = require_active_;
        return preparation;
    }
    // The admitted history snapshot is deliberately retained, not re-read
    // after the main turn publishes another record. Model binding is checked
    // against the exact measured input and actual selected catalogue.
    [[nodiscard]] ModelProjection::BoundBinding bind(model::HostCataloguePrepared receipt,
                                                     std::uint32_t timeout, bool poll) const {
        model::CountProjection layout{0, prefix_ ? "" : "[]", leading_, {}, prefix_, active_.get()};
        auto bound = ModelProjection::bind_receipt(policy_, active_.get(), transfer::move(layout),
                                                   transfer::move(receipt), timeout, poll);
        if (auto* opening = std::get_if<model::BoundGenerateOpening>(&bound);
            opening && captured_owner_ &&
            (!opening->seed.catalog || opening->seed.catalog->owner != *captured_owner_))
            return model::host_failure(model::FailureKind::invalid_request,
                                       model::Extent::not_submitted,
                                       "isolated endpoint owner changed");
        return bound;
    }
};
}
