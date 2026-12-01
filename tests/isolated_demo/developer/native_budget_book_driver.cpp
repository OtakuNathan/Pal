#include "budget_book.hpp"
#include "ir_test_support.hpp"
#include <cstdlib>
#include <source_location>
#include <cstdio>
namespace ir = pal::native_v1::ir;
namespace b = pal::native_v1::model::budget;
void check(bool ok, std::source_location where = std::source_location::current()) {
  if(!ok) {
    std::fprintf(stderr, "budget book check %u\n", where.line());
    std::abort();
  }
}
ir::Message text(ir::Role role, std::string id, std::string value, ir::Scope scope = ir::Scope::persistent) {
  ir::Message message;
  message.role = role;
  message.message_id = std::move(id);
  message.parts.emplace_back(ir::Text{std::move(value)});
  message.instruction_scope = scope;
  return message;
}
ir::MessageBatch batch(std::vector<ir::Message> values) { return ir_test::take(ir::NativeValues::seal_messages(std::move(values))); }
ir::Request request(std::vector<ir::Message> values, std::vector<ir::ToolDefinition> tools = {}) {
  ir::Request r;
  r.messages = batch(std::move(values));
  r.tools = std::move(tools);
  r.policy.max_output_tokens = 100;
  return r;
}
std::string encode(ir::Request const& r) { return ir_test::take(ir::encode_request(r)).dump(); }
std::string encode(ir::Message const& m) { return ir_test::take(ir::encode_message(m)).dump(); }
std::uint64_t expected(ir::Request const& r) { return ir_test::take(b::estimate(r)); }
int main() {
  auto system = text(ir::Role::system, "system", "rules");
  auto expired = text(ir::Role::developer, "expired", "old once", ir::Scope::next_user_message);
  auto user = text(ir::Role::user, "u", "你好");
  auto reply = text(ir::Role::assistant, "a", "response");
  auto next = text(ir::Role::user, "next", "🐔");
  auto stable = batch({system, expired});
  auto preamble = ir::Json::array().dump();
  ir::ToolDefinition tool{"read", "工具", {{"x", 1}, {"y", true}}};
  auto first = request({user}, {tool});
  first.request_instructions = "once";
  b::Book book;
  auto input = [&](ir::Request const& r, std::vector<ir::MessageBatch> pins = {}) {
    if(pins.empty()) pins = {stable};
    return b::Input{{"endpoint", "scope"}, "key", preamble, std::move(pins), encode(r)};
  };
  auto full = first;
  full.messages = batch({system, expired, user});
  auto a = book.measure(input(first));
  check(a && a.estimate == expected(full) && a.prepared_stable == 2 && !a.matched);
  a = book.measure(input(first));
  check(a && a.prepared_stable == 0 && a.estimate == expected(full));
  auto saved = book.remember({input(first), encode(reply), 12345});
  check(saved && saved.prepared_stable == 0);
  auto promoted = batch({user, reply});
  auto second = request({next}, {ir::ToolDefinition{"read", "工具", {{"y", 1}, {"x", 1.0}}}});
  second.request_instructions = "once";
  auto measured = book.measure(input(second, {stable, promoted}));
  check(measured && measured.matched && measured.baseline == 12345 && measured.growth == expected(request({next})) && measured.prepared_stable == 2);
  measured = book.measure(input(second, {stable, promoted}));
  check(measured && measured.matched && measured.prepared_stable == 0);
  auto changed = system;
  changed.parts = {ir::Text{"changed same length"}};
  auto different = batch({changed, expired});
  auto cold = book.measure(input(second, {different, promoted}));
  check(cold && !cold.matched && cold.prepared_stable == 2 && cold.baseline == 0);
  // IDs and irrelevant metadata are not Python boundary identity.
  auto equivalent = system;
  equivalent.message_id = "newid";
  equivalent.metadata["ignored"] = true;
  auto same = batch({equivalent, expired});
  measured = book.measure(input(second, {same, promoted}));
  check(measured && measured.matched && measured.prepared_stable == 2);
  second.request_instructions = "different";
  measured = book.measure(input(second, {same, promoted}));
  auto delta = request({next});
  delta.request_instructions = "different";
  check(measured && measured.matched && measured.growth == expected(delta));
  second.policy.reasoning_context = ir::ReasoningContext::current_turn;
  measured = book.measure(input(second, {same, promoted}));
  check(measured && !measured.matched);
  second.policy.reasoning_context.reset();
  book.erase_endpoint("endpoint");
  measured = book.measure(input(second, {stable, promoted}));
  check(measured && !measured.matched && measured.prepared_stable == 4);
  // Empty delta stays zero rather than the estimator's minimum of one.
  check(bool(book.remember({input(first), encode(reply), 123})));
  auto empty = request({}, first.tools);
  empty.request_instructions = first.request_instructions;
  measured = book.measure(input(empty, {stable, promoted}));
  check(measured && measured.matched && measured.growth == 0 && measured.estimate == 123);
  // Failure never mutates the last valid recipe or boundary.
  auto invalid = input(empty, {stable, promoted});
  invalid.right = "{";
  check(!book.measure(std::move(invalid)));
  measured = book.measure(input(empty, {stable, promoted}));
  check(measured && measured.matched && measured.prepared_stable == 0);
}
