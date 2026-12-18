#pragma once
#include "model_projection.hpp"
#include "epoch.hpp"

namespace pal::native_v1::prompt {
// Read-only side projection. Holds immutable semantic L and a separately
// sealed R, never an active history record, mutable table borrow or write authority.
class TransientProjection {
    model::HostCataloguePreparation preparation_;
    model::CountProjection layout_;
    std::optional<std::uint64_t> captured_owner_{};
    TransientProjection(model::HostCataloguePreparation preparation, model::CountProjection layout)
        : preparation_(std::move(preparation)), layout_(std::move(layout)) {}

  public:
    using Result = std::variant<TransientProjection, history::TableOutcome, EpochFailure>;
    [[nodiscard]] static Result
    capture(history::TurnTable& table, history::CutAuthority const& cut, EpochObservation expected,
            std::vector<EpochContribution> authors, std::string message, std::string question,
            model::HostGenerationPolicyQuery policy, model::budget::Surface surface,
            model::budget::Limits limits, ir::ToolBatch tools = {},
            ir::ActiveInput sealed_round = {}) {
        auto observed = observe_epoch(table, cut);
        if (auto* error = std::get_if<EpochFailure>(&observed))
            return *error;
        auto epoch = std::get<EpochObservation>(std::move(observed));
        if (!expected.same(epoch))
            return history::TableOutcome{history::TableCode::stale, "side-question epoch changed"};
        ir::MessageBatch fixed;
        if (epoch.cold()) {
            auto candidate = prepare_fixed_epoch(epoch.epoch, std::move(authors));
            if (auto* error = std::get_if<EpochFailure>(&candidate))
                return *error;
            fixed = std::get<ir::MessageBatch>(std::move(candidate));
        } else {
            auto pinned = table.preamble_batch(epoch.epoch, epoch.preamble);
            if (!pinned.outcome)
                return pinned.outcome;
            fixed = std::move(pinned.wire);
        }
        if (!fixed || !valid_fixed_epoch(fixed))
            return history::TableOutcome{history::TableCode::schema,
                                         "invalid side-question preamble"};
        auto projected = project_closed_continuity(
            table, cut, history::TurnTable::ClosedContinuityView::borrowed_ordinary);
        if (auto* error = std::get_if<history::TableOutcome>(&projected))
            return *error;
        if (auto* error = std::get_if<EpochFailure>(&projected))
            return *error;
        auto closed = std::get<ClosedContinuity>(std::move(projected));
        std::vector<ir::MessageBatch> leading{std::move(fixed)};
        if (closed.seed)
            leading.push_back(std::move(closed.seed));
        // Side instructions belong in R so the shared preamble stays identical.
        ir::Message user;
        user.role = ir::Role::user;
        user.message_id = std::move(message);
        user.semantic_kind = "user_request";
        user.prompt_region = ir::Region::active_input;
        user.parts.emplace_back(ir::Text{
            "This is a one-shot side question, not a continuing conversation. Prefer answering directly from the available context. "
            "If tools are needed, perform read-only operations only. Do not modify files, configuration or runtime state, send messages, or perform any other operation with write side effects. "
            "If a change is needed, explain the recommendation and leave execution to the main conversation.\n\nUser question:\n" +
            question});
        return assemble(std::move(user),
                        ir::StableBatchList(std::move(leading), std::move(closed.series)),
                        std::move(policy), std::move(surface), limits, true, std::move(tools),
                        std::move(sealed_round));
    }
    [[nodiscard]] static Result transform(std::string scope, std::string instruction,
                                          std::string source, std::uint64_t output_tokens,
                                          double temperature,
                                          model::HostGenerationPolicyQuery policy,
                                          model::budget::Limits limits) {
        policy.request = {output_tokens,
                          {},
                          {},
                          {},
                          ir::ThinkingSelection::configured,
                          {model::policy::Configured::unresolved, {}}};
        policy.persist = false;
        return text(std::move(scope), std::move(instruction), std::move(source), temperature,
                    std::move(policy), limits, true);
    }
    [[nodiscard]] static Result isolated(std::string scope, std::string instruction,
                                         std::string source, std::uint64_t owner,
                                         model::HostGenerationPolicyQuery policy,
                                         model::budget::Limits limits) {
        auto result = text(std::move(scope), std::move(instruction), std::move(source), 0.0,
                           std::move(policy), limits, false);
        if (auto* projection = std::get_if<TransientProjection>(&result))
            projection->captured_owner_ = owner;
        return result;
    }

  private:
    static Result text(std::string scope, std::string instruction, std::string source,
                       double temperature, model::HostGenerationPolicyQuery policy,
                       model::budget::Limits limits, bool require_active) {
        ir::Message system;
        system.role = ir::Role::system;
        system.prompt_region = ir::Region::stable_system;
        system.message_id = scope + ":system";
        system.parts.emplace_back(ir::Text{std::move(instruction)});
        auto fixed = ir::NativeValues::seal_messages({std::move(system)});
        if (!std::holds_alternative<ir::MessageBatch>(fixed))
            return history::TableOutcome{history::TableCode::schema,
                                         "isolated instruction refused"};
        ir::Message user;
        user.message_id = scope + ":source";
        user.prompt_region = ir::Region::active_input;
        user.semantic_kind = "user_request";
        user.parts.emplace_back(ir::Text{std::move(source)});
        model::budget::Surface surface{};
        surface.logical_scope_id = std::move(scope);
        surface.policy.tool_choice = "none";
        surface.policy.temperature = temperature;
        return assemble(std::move(user),
                        ir::StableBatchList{std::get<ir::MessageBatch>(std::move(fixed))},
                        std::move(policy), std::move(surface), limits, require_active);
    }

  private:
    static Result assemble(ir::Message user, ir::StableBatchList stable,
                           model::HostGenerationPolicyQuery policy, model::budget::Surface surface,
                           model::budget::Limits limits, bool require_active = true,
                           ir::ToolBatch tools = {}, ir::ActiveInput sealed_round = {}) {
        ir::FrozenInput prefix;
        if (sealed_round) {
            std::vector<ir::MessageSlice> ranges;
            ranges.reserve(stable.size());
            for (std::size_t i = 0; i < stable.size(); ++i) {
                auto const& batch = stable[i];
                auto range = ir::MessageSlice::select(batch, 0, batch->size());
                if (auto* error = std::get_if<ir::Error>(&range))
                    return history::TableOutcome{history::TableCode::schema, error->diagnostic};
                if (!batch->empty())
                    ranges.push_back(std::get<ir::MessageSlice>(std::move(range)));
            }
            auto closed = ir::NativeValues::seal_input(std::move(ranges));
            if (auto* error = std::get_if<ir::Error>(&closed))
                return history::TableOutcome{history::TableCode::schema, error->diagnostic};
            auto combined =
                ir::NativeValues::append_active(std::get<ir::FrozenInput>(closed), sealed_round);
            if (auto* error = std::get_if<ir::Error>(&combined))
                return history::TableOutcome{history::TableCode::schema, error->diagnostic};
            prefix = std::get<ir::FrozenInput>(std::move(combined));
            stable = {};
        }
        auto sealed = ir::NativeValues::seal_messages({std::move(user)});
        if (auto* error = std::get_if<ir::Error>(&sealed))
            return history::TableOutcome{history::TableCode::schema,
                                         "side-question message refused"};
        auto frozen = ir::NativeValues::compose_input(
            {{std::get<ir::MessageBatch>(std::move(sealed)), 0, 1, ir::Region::active_input}});
        if (!std::holds_alternative<ir::FrozenInput>(frozen))
            return history::TableOutcome{history::TableCode::schema, "side-question input refused"};
        auto active =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(std::move(frozen)));
        if (!std::holds_alternative<ir::ActiveInput>(active))
            return history::TableOutcome{history::TableCode::schema,
                                         "side-question active input refused"};
        auto right = std::get<ir::ActiveInput>(std::move(active));

        model::budget::Input budget{
            {policy.endpoint, surface.logical_scope_id},
            model::budget::BoundaryProfile{policy.generation, policy.digest},
            "[]",
            stable,
            ""};
        budget.frozen_tools = std::move(tools);
        budget.frozen_input = prefix;
        budget.active_input = right;
        budget.surface = std::move(surface);
        model::CountProjection layout{0, "[]", std::move(stable)};
        if (prefix) {
            layout.preamble.clear();
            layout.detached = std::move(prefix);
        }
        layout.active_input = right;
        model::HostCataloguePreparation preparation{
            std::move(policy), {std::move(budget), limits}, false, true, true, true};
        preparation.require_active_route = require_active;
        return TransientProjection(std::move(preparation), std::move(layout));
    }

  public:
    [[nodiscard]] bool has_tools() const noexcept {
        return bool(preparation_.budget.request.frozen_tools);
    }
    // Re-measure the exact same L and tool batch with a privately extended R.
    [[nodiscard]] bool append_round(ir::Message assistant,
                                    std::vector<ir::AuthoredToolResult> results) {
        std::vector<ir::Message> messages;
        assistant.prompt_region = ir::Region::active_input;
        messages.push_back(std::move(assistant));
        for (auto& result : results) {
            auto decoded = ir::decode_authored_tool_result(std::move(result));
            if (!std::holds_alternative<ir::ToolResult>(decoded))
                return false;
            ir::Message message;
            message.role = ir::Role::tool;
            message.message_id =
                messages.front().message_id + "-result-" + std::to_string(messages.size());
            message.semantic_kind = "tool_result";
            message.prompt_region = ir::Region::active_input;
            message.parts.emplace_back(std::get<ir::ToolResult>(std::move(decoded)));
            messages.push_back(std::move(message));
        }
        const auto count = messages.size();
        auto sealed = ir::NativeValues::seal_messages(std::move(messages));
        if (!std::holds_alternative<ir::MessageBatch>(sealed))
            return false;
        auto frozen = ir::NativeValues::compose_input(
            {{std::get<ir::MessageBatch>(std::move(sealed)), 0, count, ir::Region::active_input}});
        if (!std::holds_alternative<ir::FrozenInput>(frozen))
            return false;
        auto active =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(std::move(frozen)));
        if (!std::holds_alternative<ir::ActiveInput>(active))
            return false;
        auto joined = ir::NativeValues::join_active_input(
            layout_.active_input, std::get<ir::ActiveInput>(std::move(active)));
        if (!std::holds_alternative<ir::ActiveInput>(joined))
            return false;
        layout_.active_input = std::get<ir::ActiveInput>(std::move(joined));
        preparation_.budget.request.active_input = layout_.active_input;
        return true;
    }
    [[nodiscard]] model::HostCataloguePreparation preparation() const {
        return preparation_;
    }
    // The admitted history snapshot is deliberately retained, not re-read
    // after the main turn publishes another record. Model binding is checked
    // against the exact measured input and actual selected catalogue.
    [[nodiscard]] ModelProjection::BoundBinding bind(model::HostCataloguePrepared receipt,
                                                     std::uint32_t timeout, bool poll) const {
        auto bound = ModelProjection::bind_receipt(preparation_.policy, layout_.active_input,
                                                   layout_, std::move(receipt), timeout, poll);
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
