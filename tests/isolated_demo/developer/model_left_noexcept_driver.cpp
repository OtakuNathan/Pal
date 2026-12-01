#include "left_table.hpp"
#include "owner_cell.hpp"
#include <cstdlib>
namespace m = pal::native_v1::model;
namespace ir = pal::native_v1::ir;
void check(bool value) {
  if(!value) std::abort();
}
ir::MessageBatch batch(std::string id, std::string value, ir::Region region = ir::Region::settled_history) {
  ir::Message message;
  message.role = ir::Role::user;
  message.message_id = std::move(id);
  message.parts.emplace_back(ir::Text{std::move(value)});
  message.prompt_region = region;
  std::vector<ir::Message> messages;
  messages.push_back(std::move(message));
  auto result = ir::NativeValues::seal_messages(std::move(messages));
  check(std::holds_alternative<ir::MessageBatch>(result));
  return std::move(std::get<ir::MessageBatch>(result));
}
int main() {
  pal::native_v1::execution::OwnerCell<m::LeftTable> owner(2);
  m::LeftKey key{"endpoint", "scope"};
  auto start = batch("a", "first");
  auto first = owner.write([key, start](m::LeftTable& table) mutable { return table.update({key, 0}, m::LeftChange::replace, std::move(start)); });
  check(bool(first) && first.count == 1);
  auto right = batch("r", "right", ir::Region::active_input);
  auto old = owner.read([key, first, right](m::LeftTable const& table) mutable { return table.resolve({key, first.token}, std::move(right)); });
  check(std::holds_alternative<ir::FrozenLeftRef>(old));
  auto next = batch("b", "second");
  auto append =
      owner.write([key, first, next](m::LeftTable& table) mutable { return table.update({key, first.token}, m::LeftChange::append, std::move(next)); });
  check(bool(append) && append.count == 2 && append.token != first.token);
  auto stale = owner.read([key, first, right](m::LeftTable const& table) mutable { return table.resolve({key, first.token}, std::move(right)); });
  check(std::get<m::LeftReceipt>(stale).code == m::LeftCode::stale);
  auto duplicate =
      owner.write([key, append, start](m::LeftTable& table) mutable { return table.update({key, append.token}, m::LeftChange::append, std::move(start)); });
  check(duplicate.code == m::LeftCode::schema);
  auto overlap = owner.read([key, append, next](m::LeftTable const& table) mutable { return table.resolve({key, append.token}, std::move(next)); });
  check(std::get<m::LeftReceipt>(overlap).code == m::LeftCode::schema);
  auto current = owner.read([key, append, right](m::LeftTable const& table) mutable { return table.resolve({key, append.token}, std::move(right)); });
  auto ref = std::move(std::get<ir::FrozenLeftRef>(current));
  auto parent = ref->read([](ir::FrozenLeftData const& value) { return value.parent; });
  check(parent == std::get<ir::FrozenLeftRef>(old));
  auto changed = batch("a", "changed");
  auto replacement = owner.write(
      [key, append, changed](m::LeftTable& table) mutable { return table.update({key, append.token}, m::LeftChange::replace, std::move(changed)); });
  check(bool(replacement) && replacement.count == 1);
  check(bool(owner.write([key, replacement](m::LeftTable& table) { return table.forget({key, replacement.token}); })));
  // The prior immutable owner pin remains safe after replacement and forget.
  check(parent->read([](ir::FrozenLeftData const& value) { return value.message_count; }) == 1);
  check(ref->read([](ir::FrozenLeftData const& value) { return value.message_count; }) == 2);
}
