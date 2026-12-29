#include "command_lexer.hpp"
#include "model_selection_commit.hpp"
#include "owner_event_refs.hpp"
#include "panel_projection.hpp"
#include "pending_control.hpp"
#include "../../../src/bootstrap/plugin_confirmation.hpp"
#include <type_traits>
#include "route_registry.hpp"
#include <cstdlib>
#include <iostream>

#ifdef __cpp_exceptions
#error Native human-control business contract must compile with exceptions disabled
#endif

using namespace pal::native_v1::control;
namespace {
void check(bool ok, int line) {
    if (!ok) {
        std::cerr << "human control contract failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)
}

int main() {
    auto lexed = lex_command(" /MODEL@bot \"a b\" ");
    CHECK(lexed.present && lexed.name == "model" && lexed.arguments.size() == 1 &&
          lexed.arguments[0] == "a b");
    OwnerEventRefs refs;
    auto rejected = refs.allocate({"slash_command", "bunshin", false, false, false});
    CHECK(rejected.reference == 1 && !rejected.classification.admitted);
    auto accepted = refs.allocate({"slash_command", "channel", false, true, false});
    CHECK(accepted.reference == 2 && accepted.classification.admitted &&
          accepted.classification.kind == IngressOwnerKind::control);

    using Code = pal::native_v1::execution::GateCode;
    RouteRegistry routes;
    auto first = routes.install(
        {"owner", {{RouteKind::command, "name", 1}, {RouteKind::action, "action", 2}}});
    CHECK(first.code == Code::ok);
    auto conflict = routes.install(
        {"other", {{RouteKind::command, "other", 1}, {RouteKind::action, "action", 2}}});
    CHECK(conflict.code == Code::conflict &&
          routes.resolve({RouteKind::command, "other"}).code == Code::withdrawn);
    CHECK(routes.withdraw(first.mount).code == Code::ok);
    auto second = routes.install(
        {"owner", {{RouteKind::command, "name", 1}, {RouteKind::action, "action", 2}}});
    CHECK(second.code == Code::ok && second.mount != first.mount &&
          !routes.matches({{RouteKind::action, "action"}, first.mount, 2}));

    // Multiple independent command owners join one registry publication.
    // Slots are local to their mount; equality of slot is not authority.
    RouteRegistry grouped;
    auto existing = grouped.install({"resident", {{RouteKind::command, "status", 1}}});
    CHECK(existing.code == Code::ok && existing.generation == 1);
    auto invalid = grouped.install_batch({{"memory", {{RouteKind::command, "compact", 1}}},
                                          {"model", {{RouteKind::command, "status", 1}}}});
    CHECK(invalid.code == Code::conflict && invalid.generation == 1 && invalid.mounts.empty());
    CHECK(grouped.resolve({RouteKind::command, "compact"}).code == Code::withdrawn);
    auto duplicate = grouped.install_batch({{"memory", {{RouteKind::command, "compact", 1}}},
                                            {"model", {{RouteKind::command, "compact", 2}}}});
    CHECK(duplicate.code == Code::conflict && grouped.status().generation == 1);
    auto malformed = grouped.install_batch({{"memory", {{RouteKind::command, "compact", 1}}},
                                            {"model", {{RouteKind::command, "bad-name", 1}}}});
    CHECK(malformed.code == Code::invalid && grouped.status().generation == 1);
    auto installed = grouped.install_batch(
        {{"memory", {{RouteKind::command, "compact", 1}}},
         {"model", {{RouteKind::command, "model", 1}, {RouteKind::command, "models", 1}}}});
    CHECK(installed.code == Code::ok && installed.generation == 2 && installed.mounts.size() == 2);
    auto memory = installed.mounts[0], model = installed.mounts[1];
    CHECK(memory.value != model.value && memory.value != existing.mount &&
          model.value != existing.mount);
    CHECK(grouped.matches({{RouteKind::command, "compact"}, memory.value, 1}) &&
          grouped.matches({{RouteKind::command, "model"}, model.value, 1}) &&
          grouped.matches({{RouteKind::command, "models"}, model.value, 1}));
    CHECK(!grouped.matches({{RouteKind::command, "model"}, memory.value, 1}));
    auto commands = grouped.command_catalogue();
    CHECK(commands.generation == 2 && commands.rows.size() == 3 &&
          commands.rows[2].name == "model" &&
          commands.rows[2].aliases == std::vector<std::string>{"models"});
    {
        auto replacement = grouped;
        auto batch = []() {
            return std::vector<Contribution>{
                {"memory", {{RouteKind::command, "model", 1}}},
                {"model",
                 {{RouteKind::command, "compact", 1}, {RouteKind::action, "new_action", 2}}}};
        };
        CHECK(replacement.replace_batch({memory, memory}, batch()).code == Code::invalid);
        CHECK(replacement.replace_batch({memory, {0}}, batch()).code == Code::withdrawn);
        CHECK(replacement.replace_batch({memory}, batch()).code == Code::conflict);
        auto broken = batch();
        broken.back().routes.push_back({RouteKind::command, "status", 3});
        CHECK(replacement.replace_batch({memory, model}, pal::native_v1::transfer::move(broken))
                  .code == Code::conflict);
        CHECK(replacement.status().generation == 2 &&
              replacement.matches({{RouteKind::command, "models"}, model.value, 1}));
        auto swapped = replacement.replace_batch({memory, model}, batch());
        CHECK(swapped.code == Code::ok && swapped.generation == 3 && swapped.mounts.size() == 2);
        CHECK(replacement.matches({{RouteKind::command, "model"}, swapped.mounts[0].value, 1}));
        CHECK(replacement.matches({{RouteKind::action, "new_action"}, swapped.mounts[1].value, 2}));
        CHECK(replacement.resolve({RouteKind::command, "models"}).code == Code::withdrawn);
        CHECK(replacement.matches({{RouteKind::command, "status"}, existing.mount, 1}));
        CHECK(replacement.replace_batch({memory, model}, batch()).code == Code::withdrawn &&
              replacement.status().generation == 3);
    }
    auto failed_close = grouped.withdraw_batch({memory, {0}});
    CHECK(failed_close.code == Code::withdrawn && failed_close.generation == 2 &&
          grouped.matches({{RouteKind::command, "compact"}, memory.value, 1}));
    auto repeated = grouped.withdraw_batch({model, model});
    CHECK(repeated.code == Code::invalid && grouped.status().generation == 2);
    auto retired_group = grouped.withdraw_batch({memory, model});
    CHECK(retired_group.code == Code::ok && retired_group.generation == 3 &&
          retired_group.mounts.size() == 2);
    CHECK(grouped.matches({{RouteKind::command, "status"}, existing.mount, 1}));
    CHECK(grouped.resolve({RouteKind::command, "model"}).code == Code::withdrawn &&
          grouped.resolve({RouteKind::command, "models"}).code == Code::withdrawn &&
          grouped.resolve({RouteKind::command, "compact"}).code == Code::withdrawn);
    auto restored = grouped.install({"model", {{RouteKind::command, "model", 1}}});
    CHECK(restored.code == Code::ok && restored.generation == 4 && restored.mount != model.value);
    CHECK(!grouped.matches({{RouteKind::command, "model"}, model.value, 1}) &&
          grouped.matches({{RouteKind::command, "model"}, restored.mount, 1}));

    auto panel = project_panel({{{"name", "/name <x>", "  Alpha [a] *b*  "}, {"empty", "", ""}}});
    CHECK(
        panel.text ==
        "# Pal Control Panel\n\n**Commands**\n- **/name &#60;x&#62;** —   Alpha &#91;a&#93; \\*b\\*  \n- **/empty** — No description\\.");
    CHECK(panel.menu.size() == 1 && panel.menu.front().name == "name" &&
          panel.menu.front().description == "Alpha [a] *b*");
    CHECK(project_panel({}).text == "# Pal Control Panel\n\n**Commands**");

    namespace b = pal::native_v1::bootstrap;
    static_assert(!std::is_copy_constructible_v<b::ConfirmedPluginAction>);
    static_assert(!std::is_constructible_v<b::PluginControlInput, b::PluginPreparedAction>);
    b::PluginConfirmation confirmations;
    auto prepare = [] { return b::PluginPreparedAction{{"demo", "ping", 1, 2, 3, {}}, "payload"}; };
    CHECK(confirmations.publish(7, "test", 10, prepare()));
    CHECK(!confirmations.publish(7, "new", 11, prepare()));
    CHECK(std::get<PendingCode>(confirmations.consume(7, "test", 60010)) == PendingCode::expired);
    CHECK(!confirmations.active());
    CHECK(confirmations.publish(7, "test", 10, prepare()));
    CHECK(std::get<PendingCode>(confirmations.consume(8, "test", 11)) == PendingCode::stale);
    CHECK(!confirmations.active());
    CHECK(confirmations.publish(7, "test", 10, prepare()));
    CHECK(
        std::holds_alternative<b::ConfirmedPluginAction>(confirmations.consume(7, "test", 60009)));
    CHECK(std::get<PendingCode>(confirmations.consume(7, "test", 60009)) == PendingCode::missing);

    PendingControls pending;
    auto draft =
        pending.publish({{"scope", "model_switch"}, "request", 100, true, PendingStage::confirm});
    CHECK(draft.code == PendingCode::ok);
    CHECK(pending
              .transition(
                  {{"scope", "model_switch"}, "request", draft.token, PendingEvent::confirm, 99})
              .confirmed);
    CHECK(pending
              .transition(
                  {{"scope", "model_switch"}, "request", draft.token, PendingEvent::begin, 99})
              .stage == PendingStage::executing);
    CHECK(pending
              .transition(
                  {{"scope", "model_switch"}, "request", draft.token, PendingEvent::expire, 101})
              .code == PendingCode::busy);
    CHECK(pending.invalidate(true).tokens.size() == 1);

    SelectionCommit selection({"old", "new", "high", "digest", 1});
    CHECK(selection.settle(SelectionEffect::published).code == SelectionCode::invalid);
    CHECK(selection.settle(SelectionEffect::access_rearmed).access_rearmed);
    CHECK(selection.settle(SelectionEffect::retired).transport_retired);
    CHECK(selection.authorize({"changed", "digest", 1}).code == SelectionCode::conflict);
    auto failure = selection.settle(SelectionEffect::fail);
    CHECK(failure.code == SelectionCode::ok && failure.access_rearmed &&
          failure.transport_retired && !failure.settings_committed);
    auto advice = switch_advice({"old", "new", true, true, false, false, 100, 20, 10});
    CHECK(advice.fixed_fits && advice.compact_required && advice.history_budget == 80);
    namespace policy_model = pal::native_v1::model;
    using S = policy_model::SwitchStrategy;
    constexpr policy_model::SwitchTable switch_routes{
        {S::semantic_compact, S::native_compact, S::direct, S::direct}};
    CHECK(policy_model::plan_switch({"old", "new", true, true, false, false, 100, 20, 10},
                                    switch_routes, true, true)
              .strategy == S::direct);
    CHECK(policy_model::plan_switch({"old", "new", true, true, false, true, 100, 20, 10},
                                    switch_routes, true, true)
              .strategy == S::native_compact);
    CHECK(policy_model::plan_switch({"old", "new", true, true, false, true, 100, 20, 10},
                                    switch_routes, true, false)
              .strategy == S::semantic_compact);
    CHECK(!policy_model::plan_switch({"old", "new", true, true, false, false, 100, 100, 10},
                                     switch_routes, true, true)
               .fixed_fits);
    // A strategy image can restrict a route but cannot grant missing capabilities.
    constexpr policy_model::SwitchTable invalid_routes{
        {S::native_compact, S::direct, S::direct, S::direct}};
    CHECK(invalid_routes.select(false, false) == S::semantic_compact);
    CHECK(invalid_routes.select(false, true) == S::semantic_compact);
    std::cout
        << "native human control grammar, ingress, route and commit ownership passed with exceptions disabled\n";
}
