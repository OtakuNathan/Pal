#pragma once
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <map>
#include <set>
#include "pal_native/thread_affinity.hpp"
#include "pal_native/drain.hpp"
#include <lease/lease.hpp>

namespace pal::native_v1::history::role_recall {
inline constexpr unsigned contract_version = 1;
enum class Code : unsigned { ok, wrong_thread, invalid, missing, invalid_version };
struct Entry {
  std::string identity, ref, kind, scope, source;
};
struct Batch {
  std::vector<Entry> entries;
};
struct Identities {
  std::vector<std::string> values;
};
struct RowsReceipt {
  Code code;
  std::vector<std::pair<std::string, std::string>> rows{};
};
struct SourcesReceipt {
  Code code;
  std::vector<std::string> sources{};
};
struct CountReceipt {
  Code code;
  std::size_t count{};
};
inline bool memory_ref(std::string_view value) noexcept { return value.starts_with("fact:") || value.starts_with("case:"); }
inline bool valid(std::string_view identity, std::string_view ref) noexcept {
  return !identity.empty() && identity.find('\0') == identity.npos && memory_ref(ref) && ref.find('\0') == ref.npos;
}
inline bool eligible(Entry const* value) {
  return memory_ref(value->ref) && text::strip(value->kind) != "behavior_rule" && text::strip(value->scope) != "behavior" &&
         text::strip(value->source) != "behavior_advice";
}
// One role owns this small source ledger on its existing owner thread.
// No provider access, history/body scan, or workflow authority is here.
class Owner {
  const bool valid_;
  const ThreadAffinity thread_{};
  std::map<std::string, std::string, std::less<>> rows_;
  Code admitted() const noexcept { return !valid_ ? Code::invalid_version : !thread_.here() ? Code::wrong_thread : Code::ok; }

public:
  explicit Owner(unsigned version) noexcept : valid_(version == contract_version) {}
  Owner(Owner const&) = delete;
  Owner& operator=(Owner const&) = delete;
  Code record(Batch incoming) {
    if(auto code = admitted(); code != Code::ok) return code;
    // Prepare/validate the entire eligible batch before touching live data.
    std::vector<std::pair<std::string, std::string>> pending;
    pending.reserve(incoming.entries.size());
    for(auto entry : transfer::Drain{transfer::move(incoming).entries}) {
      if(!eligible(&entry)) continue;
      if(!valid(entry.identity, entry.ref)) return Code::invalid;
      auto identity = std::exchange(entry.identity, {});
      pending.emplace_back(transfer::move(identity), transfer::move(entry).ref);
    }
    for(auto item : transfer::Drain{transfer::move(pending)}) {
      auto identity = std::exchange(item.first, {});
      rows_.insert_or_assign(transfer::move(identity), transfer::move(item).second);
    }
    return Code::ok;
  }
  Code assign(std::string identity, std::string ref) {
    if(auto code = admitted(); code != Code::ok) return code;
    if(!valid(identity, ref)) return Code::invalid;
    rows_.insert_or_assign(transfer::move(identity), transfer::move(ref));
    return Code::ok;
  }
  Code erase(std::string identity) {
    if(auto code = admitted(); code != Code::ok) return code;
    return rows_.erase(identity) ? Code::ok : Code::missing;
  }
  Code remove(Identities removed) {
    if(auto code = admitted(); code != Code::ok) return code;
    std::set<std::string, std::less<>> identities(std::make_move_iterator(removed.values.begin()), std::make_move_iterator(removed.values.end()));
    for(auto it = rows_.begin(); it != rows_.end();) {
      if(identities.contains(it->first) || identities.contains(it->second)) rows_.erase(it++);
      else ++it;
    }
    return Code::ok;
  }
  Code clear() noexcept {
    if(auto code = admitted(); code != Code::ok) return code;
    rows_.clear();
    return Code::ok;
  }
  Code restore(std::string raw) {
    if(auto code = admitted(); code != Code::ok) return code;
    auto decoded = ir::split_json_object_strict(raw);
    auto* fields = std::get_if<ir::JsonObjectMembers>(&decoded);
    if(!fields) return Code::invalid;
    std::map<std::string, std::string, std::less<>> candidate;
    for(auto field : transfer::Drain{std::get<ir::JsonObjectMembers>(transfer::move(decoded))}) {
      auto parsed = ir::parse_json(field.value);
      auto* value = std::get_if<ir::Json>(&parsed);
      if(!value || !value->is_string()) return Code::invalid;
      auto ref = value->get<std::string>();
      if(!valid(field.key, ref)) return Code::invalid;
      if(!candidate.emplace(transfer::move(field).key, transfer::move(ref)).second) return Code::invalid;
    }
    lease::access::make_rw(rows_).assign(transfer::move(candidate));
    return Code::ok;
  }
  CountReceipt count() const noexcept {
    if(auto code = admitted(); code != Code::ok) return {code};
    return {Code::ok, rows_.size()};
  }
  RowsReceipt read() const {
    if(auto code = admitted(); code != Code::ok) return {code};
    return {Code::ok, {rows_.begin(), rows_.end()}};
  }
  SourcesReceipt sources(Identities excluded) const {
    if(auto code = admitted(); code != Code::ok) return {code};
    std::set<std::string, std::less<>> removed(std::make_move_iterator(excluded.values.begin()), std::make_move_iterator(excluded.values.end())), refs;
    for(auto it = rows_.cbegin(); it != rows_.cend(); ++it)
      if(!removed.contains(it->second)) refs.insert(it->second);
    return {Code::ok, {refs.begin(), refs.end()}};
  }
};
}
