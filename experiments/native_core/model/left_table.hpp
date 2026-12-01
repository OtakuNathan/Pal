#pragma once
#include "pal_native/prompt_ir.hpp"
#include <map>
#include <set>
#define SM_DEF "left_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::model {
struct LeftKey {
  std::string endpoint, scope;
  auto operator<=>(LeftKey const&) const = default;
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
  explicit operator bool() const noexcept { return code == LeftCode::ok; }
};
enum class LeftChange { replace, append };
struct LeftUpdate {
  LeftAccess base;
  LeftChange change = LeftChange::replace;
  std::string segment;
};
struct LeftMachine final : jacquard::ModelLeftPhase::Machine<LeftMachine> {
  struct Rules {
    template <State F, Event E, State T> constexpr bool operator()(trans_t<F, E, T>, LeftMachine&) const noexcept { return true; }
  };
  using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(LeftMachine::validate_rulebook());
class LeftTable {
  using Ids = std::set<std::string, std::less<>>;
  struct Entry {
    LeftMachine phase;
    std::uint64_t identity = 0, token = 0, generation = 0;
    ir::FrozenLeftRef value;
    std::size_t count = 0;
    Ids ids;
  };
  std::map<LeftKey, Entry, std::less<>> values_;
  std::uint64_t next_ = 1;
  std::size_t limit_;
  static bool valid(LeftKey const& key) noexcept {
    return !key.endpoint.empty() && !key.scope.empty() && key.endpoint.size() <= 512 && key.scope.size() <= 512;
  }
  static LeftReceipt error(ir::Error value) noexcept {
    auto code = value.kind == ir::ErrorKind::limit ? LeftCode::limit : value.kind == ir::ErrorKind::syntax ? LeftCode::syntax : LeftCode::schema;
    return {code, value.diagnostic};
  }
  [[noreturn]] static void broken() noexcept {
    std::fputs("native model left publication invariant\n", stderr);
    std::terminate();
  }
  static void forget(Entry& entry) noexcept {
    if(!entry.phase.dispatch<LeftMachine::Event::Forget>()) broken();
  }

public:
  explicit LeftTable(std::size_t limit) : limit_(limit) {}
  LeftReceipt update(LeftAccess base, LeftChange change, ir::MessageBatch segment) {
    if(!valid(base.key) || !segment || segment->empty()) return {LeftCode::invalid, "invalid native left update"};
    auto found = values_.find(base.key);
    const bool present = found != values_.end();
    if((present ? found->second.token : 0) != base.token || (!present && change == LeftChange::append)) return {LeftCode::stale, "native left base changed"};
    if(!present && values_.size() >= limit_) return {LeftCode::capacity, "native left scope capacity"};
    if(!next_) return {LeftCode::exhausted, "native left token exhausted"};
    const bool append = change == LeftChange::append;
    Ids added;
    for(auto const& message : *segment) {
      if(message.prompt_region != ir::Region::stable_system && message.prompt_region != ir::Region::settled_history)
        return {LeftCode::schema, "active message cannot enter frozen left"};
      if(!added.emplace(message.message_id).second || (append && found->second.ids.contains(message.message_id)))
        return {LeftCode::schema, "duplicate frozen left message identity"};
    }
    const auto generation = present ? found->second.generation : 0;
    if(!append && generation == std::numeric_limits<std::uint64_t>::max()) return {LeftCode::exhausted, "native left generation exhausted"};
    const auto next_generation = append ? generation : generation + 1;
    const auto identity = present ? found->second.identity : next_;
    const auto token = next_;
    ir::LeftStamp stamp{"model-left-" + std::to_string(identity), "cut-" + std::to_string(token), token, next_generation};
    auto sealed = ir::NativeValues::seal_left(std::move(stamp), std::move(segment), append ? found->second.value : ir::FrozenLeftRef{});
    if(auto* failed = std::get_if<ir::Error>(&sealed)) return error(*failed);
    auto value = std::move(std::get<ir::FrozenLeftRef>(sealed));
    auto count = value->read([](ir::FrozenLeftData const& data) { return data.message_count; });
    // Everything fallible is detached above. Publish the exact prepared
    // value; an append merges only changed ID nodes, never rescans L.
    if(!present) {
      std::map<LeftKey, Entry, std::less<>> detached;
      auto [where, inserted] = detached.try_emplace(std::move(base.key));
      if(!inserted || !where->second.phase.dispatch<LeftMachine::Event::Replace>()) broken();
      auto& entry = where->second;
      entry.identity = identity;
      entry.token = token;
      entry.generation = next_generation;
      entry.value = std::move(value);
      entry.count = count;
      entry.ids = std::move(added);
      values_.merge(detached);
      if(!detached.empty()) broken();
    } else {
      auto& entry = found->second;
      if(append) {
        if(!entry.phase.dispatch<LeftMachine::Event::Append>()) broken();
        entry.ids.merge(added);
        if(!added.empty()) broken();
      } else {
        if(!entry.phase.dispatch<LeftMachine::Event::Replace>()) broken();
        entry.ids = std::move(added);
      }
      entry.token = token;
      entry.generation = next_generation;
      entry.count = count;
      entry.value = std::move(value);
    }
    ++next_;
    return {LeftCode::ok, {}, token, count};
  }
  std::variant<ir::FrozenLeftRef, LeftReceipt> resolve(LeftAccess access, ir::MessageBatch right) const {
    auto found = values_.find(access.key);
    if(found == values_.end() || found->second.token != access.token || !access.token) return LeftReceipt{LeftCode::stale, "native left token stale"};
    if(!right) return LeftReceipt{LeftCode::schema, "missing right batch"};
    for(auto const& message : *right)
      if(found->second.ids.contains(message.message_id)) return LeftReceipt{LeftCode::schema, "right overlaps frozen left identity"};
    return found->second.value;
  }
  LeftReceipt forget(LeftAccess access) noexcept {
    auto found = values_.find(access.key);
    if(!valid(access.key)) return {LeftCode::invalid, "invalid native left scope"};
    if(found == values_.end() || found->second.token != access.token) return {LeftCode::stale, "native left base changed"};
    forget(found->second);
    values_.erase(found);
    return {};
  }
  void erase_endpoint(std::string const& endpoint) noexcept {
    for(auto it = values_.begin(); it != values_.end();) {
      if(it->first.endpoint == endpoint) {
        forget(it->second);
        it = values_.erase(it);
      } else ++it;
    }
  }
  void retain(std::set<std::string, std::less<>> const& endpoints) noexcept {
    for(auto it = values_.begin(); it != values_.end();) {
      if(!endpoints.contains(it->first.endpoint)) {
        forget(it->second);
        it = values_.erase(it);
      } else ++it;
    }
  }
  void clear() noexcept {
    for(auto& [key, entry] : values_) {
      (void)key;
      forget(entry);
    }
    values_.clear();
  }
};
}
