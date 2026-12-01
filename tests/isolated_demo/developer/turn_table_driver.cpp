#include "turn_table.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Turn table driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::history;
namespace ir = pal::native_v1::ir;
void check(bool value) {
  if(!value) {
    std::cerr << "turn table contract failed\n";
    std::abort();
  }
}
std::string turn(std::string id, std::string state = "active", std::uint64_t revision = 0, std::string text = {}) {
  auto messages = ir::Json::array();
  if(!text.empty()) {
    ir::Message message;
    message.message_id = "m";
    message.parts.emplace_back(ir::Text{std::move(text)});
    messages.push_back(std::get<ir::Json>(ir::encode_message(message)));
  }
  return ir::Json{
      {"turn_id", std::move(id)}, {"state", std::move(state)}, {"revision", revision}, {"metadata", ir::Json::object()}, {"messages", std::move(messages)}}
      .dump();
}
int main() {
  TurnTable table;
  auto a = table.prepare(TableChange::append, {{turn("L", "settled", 0, "original")}});
  check(bool(a.outcome) && a.tokens.size() == 1);
  check(table.index().keys.empty());
  check(table.publish(a.ticket).code == TableCode::ok);
  check(table.publish(a.ticket).code == TableCode::wrong_ticket);
  auto key = table.lookup("L");
  check(key.outcome.code == TableCode::ok && key.token.value == a.tokens[0]);
  check(table.read("L", key.token).payload == turn("L", "settled", 0, "original"));
  auto sealed = std::get<ir::MessageBatch>(table.read_messages("L", key.token));
  check(bool(sealed) && sealed == std::get<ir::MessageBatch>(table.read_messages("L", key.token)));
  auto dup = table.prepare(TableChange::append, {{turn("L")}});
  check(dup.outcome.code == TableCode::duplicate);
  auto invalid = table.prepare(TableChange::replace_all, {{turn("X"), "bad json"}});
  check(invalid.outcome.code == TableCode::syntax && table.index().keys.size() == 1);
  auto old = table.prepare(TableChange::replace_all, {{turn("new", "settled")}});
  auto reentrant = table.prepare(TableChange::append, {{turn("R")}});
  check(bool(old.outcome) && bool(reentrant.outcome));
  check(table.publish(reentrant.ticket).code == TableCode::ok);
  check(table.publish(old.ticket).code == TableCode::stale);
  check(table.abort(old.ticket).code == TableCode::ok);
  check(table.abort(old.ticket).code == TableCode::wrong_ticket);
  check(table.index().keys.size() == 2);
  auto new_l = table.prepare(TableChange::replace, {{turn("L", "settled", 1)}});
  check(bool(new_l.outcome) && bool(table.publish(new_l.ticket)));
  check(table.read("L", key.token).outcome.code == TableCode::stale);
  check(std::get<TableOutcome>(table.read_messages("L", key.token)).code == TableCode::stale);
  check(sealed->size() == 1 && std::get<ir::Text>(sealed->front().parts.front()).text == "original");
  auto rollback = table.prepare(TableChange::replace, {{turn("L", "settled", 0)}});
  check(bool(rollback.outcome) && bool(table.publish(rollback.ticket)));
  check(table.lookup("L").token.value != key.token.value);
  auto batch = table.prepare(TableChange::replace_all, {{turn("a"), turn("a")}});
  check(batch.outcome.code == TableCode::duplicate);
  std::thread other([&] {
    check(table.index().outcome.code == TableCode::wrong_owner);
    check(table.prepare(TableChange::replace_all, {}).outcome.code == TableCode::wrong_owner);
    check(table.publish({1}).code == TableCode::wrong_owner);
  });
  other.join();
  auto reset = table.prepare(TableChange::replace_all, {});
  check(bool(reset.outcome) && bool(table.publish(reset.ticket)));
  check(table.index().keys.empty() && table.lookup("L").outcome.code == TableCode::missing);
  TurnTable exhausted({std::numeric_limits<std::uint64_t>::max()});
  check(exhausted.prepare(TableChange::append, {{turn("R")}}).outcome.code == TableCode::exhausted);
  std::cout << "native L1 table detached publication, stale guard and rollback passed\n";
}
