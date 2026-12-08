#include "command_lexer.hpp"
#include "model_selection_commit.hpp"
#include "owner_event_refs.hpp"
#include "panel_projection.hpp"
#include "pending_control.hpp"
#include "route_registry.hpp"
#include <cstdlib>
#include <iostream>

#ifdef __cpp_exceptions
#error Native human-control business contract must compile with exceptions disabled
#endif

using namespace pal::native_v1::control;
namespace {
void check(bool ok, int line) {
  if(!ok) {
    std::cerr << "human control contract failed at line " << line << '\n';
    std::exit(1);
  }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)
}

int main() {
  auto lexed = lex_command(" /MODEL@bot \"a b\" ");
  CHECK(lexed.present && lexed.name == "model" && lexed.arguments.size() == 1 && lexed.arguments[0] == "a b");
  OwnerEventRefs refs;
  auto rejected = refs.allocate({"slash_command", "bunshin", false, false, false});
  CHECK(rejected.reference == 1 && !rejected.classification.admitted);
  auto accepted = refs.allocate({"slash_command", "channel", false, true, false});
  CHECK(accepted.reference == 2 && accepted.classification.admitted && accepted.classification.kind == IngressOwnerKind::control);

  using Code = pal::native_v1::execution::GateCode;
  RouteRegistry routes;
  auto first = routes.install({"owner", {{RouteKind::command, "name", 1}, {RouteKind::action, "action", 2}}});
  CHECK(first.code == Code::ok);
  auto conflict = routes.install({"other", {{RouteKind::command, "other", 1}, {RouteKind::action, "action", 2}}});
  CHECK(conflict.code == Code::conflict && routes.resolve({RouteKind::command, "other"}).code == Code::withdrawn);
  CHECK(routes.withdraw(first.mount).code == Code::ok);
  auto second = routes.install({"owner", {{RouteKind::command, "name", 1}, {RouteKind::action, "action", 2}}});
  CHECK(second.code == Code::ok && second.mount != first.mount && !routes.matches({{RouteKind::action, "action"}, first.mount, 2}));

  auto panel = project_panel({{{"name", "/name <x>", "  Alpha [a] *b*  "}, {"empty", "", ""}}});
  CHECK(panel.text == "# Pal Control Panel\n\n**Commands**\n- **/name &#60;x&#62;** —   Alpha &#91;a&#93; \\*b\\*  \n- **/empty** — No description\\.");
  CHECK(panel.menu.size() == 1 && panel.menu.front().name == "name" && panel.menu.front().description == "Alpha [a] *b*");
  CHECK(project_panel({}).text == "# Pal Control Panel\n\n**Commands**");

  PendingControls pending;
  auto draft = pending.publish({{"scope", "model_switch"}, "request", 100, true, PendingStage::confirm});
  CHECK(draft.code == PendingCode::ok);
  CHECK(pending.transition({{"scope", "model_switch"}, "request", draft.token, PendingEvent::confirm, 99}).confirmed);
  CHECK(pending.transition({{"scope", "model_switch"}, "request", draft.token, PendingEvent::begin, 99}).stage == PendingStage::executing);
  CHECK(pending.transition({{"scope", "model_switch"}, "request", draft.token, PendingEvent::expire, 101}).code == PendingCode::busy);
  CHECK(pending.invalidate(true).tokens.size() == 1);

  SelectionCommit selection({"old", "new", "high", "digest", 1});
  CHECK(selection.settle(SelectionEffect::published).code == SelectionCode::invalid);
  CHECK(selection.settle(SelectionEffect::access_rearmed).access_rearmed);
  CHECK(selection.settle(SelectionEffect::retired).transport_retired);
  CHECK(selection.authorize({"changed", "digest", 1}).code == SelectionCode::conflict);
  auto failure = selection.settle(SelectionEffect::fail);
  CHECK(failure.code == SelectionCode::ok && failure.access_rearmed && failure.transport_retired && !failure.settings_committed);
  auto advice = switch_advice({"old", "new", true, true, false, false, 100, 20, 10});
  CHECK(advice.fixed_fits && advice.compact_required && advice.history_budget == 80);
  std::cout << "native human control grammar, ingress, route and commit ownership passed with exceptions disabled\n";
}
