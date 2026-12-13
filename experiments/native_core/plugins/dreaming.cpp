#include "dreaming_index.hpp"
#include "dreaming_run.hpp"
#include "dreaming_neighbors.hpp"
#include "dreaming_cache.hpp"
#include "dreaming_plan.hpp"
#include "dreaming_image.hpp"
#include "pal_native/text_trim.hpp"
#include <nlohmann/json.hpp>
#include <set>
#include <map>
namespace pal::native_v1::dreaming {
using J = nlohmann::json;
static J field(J const& row, char const* key) noexcept {
  auto it = row.find(key);
  return it == row.end() ? J(nullptr) : *it;
}
static std::string str(J const& row, char const* key) noexcept {
  auto it = row.find(key);
  return it != row.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
static bool present(J const& x) noexcept {
  if(x.is_null()) return false;
  if(x.is_boolean()) return x.get<bool>();
  if(x.is_number()) return x.get<double>() != 0;
  return x.is_string() ? !x.get_ref<const std::string&>().empty() : !x.empty();
}
static std::string event(J const& doc) noexcept {
  auto payload = field(doc, "payload");
  auto id = field(payload, "event_id");
  if(!present(id)) id = field(payload, "source_event_id");
  if(!id.is_string()) return {};
  auto value = id.get<std::string>();
  return text::strip(value).empty() ? std::string{} : value;
}
static Receipt invalid(std::string reason) noexcept { return {Status::invalid, std::move(reason)}; }
static Receipt invoke(Action action, std::string body) noexcept;
static Receipt apply_review(J input) noexcept {
  auto& batches = input["batches"];
  if(!batches.is_array() || !input["terms"].is_object()) return invalid("invalid reviewed batch");
  std::vector<bootstrap::ReviewedMerge> entries;
  auto replacements = J::array();
  for(auto& group : batches) {
    if(!group.is_object()) return invalid("invalid reviewed cluster");
    auto plan = invoke(Action::writes, group.dump());
    if(plan.status != Status::ok) return plan;
    auto writes = J::parse(plan.text, nullptr, false);
    if(!writes.is_array()) return invalid("invalid reviewed writes");
    std::map<std::string, uint64_t> versions;
    for(auto& doc : group["cluster"]["members"]) {
      if(!doc["content_revision"].is_number_unsigned()) return invalid("missing review revision");
      versions.emplace(str(doc, "document_id"), doc["content_revision"].get<uint64_t>());
    }
    for(auto& row : writes) {
      bootstrap::ReviewedMerge item{row["request"].dump(), row["revision"].get<uint64_t>(), {}};
      auto& refs = row["request"]["payload"]["source_refs"];
      for(auto& key : refs) {
        auto entry = versions.find(key.get<std::string>());
        if(entry == versions.end()) return invalid("unknown review source");
        item.sources.emplace_back(entry->first, entry->second);
      }
      entries.push_back(std::move(item));
      replacements.push_back({{"source_refs", refs}});
    }
  }
  if(entries.empty()) return {Status::ok, "[]"};
  auto image = index::load(input);
  if(!image) return index::failure("Dreaming SQLite image unavailable");
  auto tokens = [terms = std::move(input["terms"])](std::string encoded) {
    auto texts = J::parse(encoded, nullptr, false);
    if(!texts.is_array()) return std::string{};
    auto result = J::array();
    for(auto& text : texts) {
      if(!text.is_string()) return std::string{};
      auto found = terms.find(text.get<std::string>());
      if(found == terms.end()) return std::string{};
      result.push_back(*found);
    }
    return result.dump();
  };
  auto ids = image->private_merge(std::move(entries), std::move(tokens));
  if(!ids || ids->size() != replacements.size()) return index::failure("Dreaming private merge unconfirmed; verify candidate source revisions");
  for(size_t i = 0; i < ids->size(); ++i) replacements[i]["new_ref"] = std::move((*ids)[i]);
  return {Status::ok, replacements.dump()};
}
static Receipt invoke(Action action, std::string body) noexcept {
  auto input = J::parse(body, nullptr, false);
  if(!input.is_object()) return invalid("invalid dreaming request");
  if(action == Action::lookup || action == Action::save) return cache::dispatch(action, std::move(input));
  if(action == Action::scheduled || action == Action::record || action == Action::reject) return run::apply(action, std::move(input));
  if(action == Action::merge) return apply_review(std::move(input));
  if(action == Action::index) return index::refresh(std::move(input));
  if(action == Action::discover) return neighbors::discover_all(std::move(input));
  if(action == Action::seed) return plan::seed(std::move(input));
  if(action == Action::tree) return plan::tree(std::move(input));
  auto cluster = field(input, "cluster");
  auto kind = str(cluster, "kind");
  auto members = field(cluster, "members");
  if((kind != "fact" && kind != "case") || !members.is_array() || members.empty() || str(cluster, "cluster_id").empty())
    return invalid("invalid dreaming cluster");
  std::map<std::string, J> docs;
  std::set<std::string> events;
  bool pair = false;
  for(auto& doc : members) {
    auto id = str(doc, "document_id");
    if(id.empty() || str(doc, "document_kind") != kind || !doc.contains("scope")) return invalid("invalid dreaming member");
    if(kind == "case") {
      auto key = event(doc);
      if(!key.empty() && !events.insert(std::move(key)).second) pair = true;
    }
    if(!docs.emplace(std::move(id), std::move(doc)).second) return invalid("duplicate dreaming member");
  }
  if(action == Action::classify) {
    if(kind == "case" && !pair) return {Status::ok, "No shared explicit event identity; similar incident descriptions remain separate"};
    if(docs.size() < 2) return {Status::ok, "No duplicate candidate in this group"};
    return {Status::ok, {}};
  }
  if(action != Action::validate && action != Action::enrich && action != Action::writes) return {Status::unavailable, "unknown dreaming action"};
  auto result = field(input, "result");
  if(str(result, "cluster_id") != str(cluster, "cluster_id")) return invalid("unknown cluster id");
  auto keep = field(result, "keep_refs"), merges = field(result, "merges");
  if(!keep.is_array() || !merges.is_array()) return invalid("invalid dreaming result");
  std::set<std::string> assigned;
  bool coverage = true;
  for(auto const& key : keep) {
    if(!key.is_string()) return invalid("invalid dreaming reference");
    auto id = key.get<std::string>();
    if(!docs.contains(id) || !assigned.insert(id).second) coverage = false;
  }
  for(auto const& merge : merges) {
    auto refs = field(merge, "source_refs"), entry = field(merge, "entry");
    if(!refs.is_array() || refs.size() < 2 || !entry.is_object()) return invalid("invalid dreaming merge");
    std::set<J> identities, canonical;
    std::set<std::string> shared;
    std::set<std::string> populated;
    constexpr const char* star[] = {"situation_text", "task_text", "action_text", "result_text"};
    for(auto const& key : refs) {
      auto id = key.is_string() ? key.get<std::string>() : std::string{};
      auto it = docs.find(id);
      if(it == docs.end()) return invalid("merge includes a reference or an unknown primary member");
      if(!assigned.insert(id).second) coverage = false;
      auto const& doc = it->second;
      identities.insert(J::array({field(doc, "scope"), field(doc, "task_id")}));
      auto canonical_key = field(doc, "canonical_key");
      if(present(canonical_key)) canonical.insert(std::move(canonical_key));
      if(kind == "case") {
        shared.insert(event(doc));
        auto payload = field(doc, "payload");
        for(auto name : star)
          if(present(field(payload, name))) populated.insert(name);
      }
    }
    if(identities.size() != 1) return invalid("merge crosses kind, scope or task identity");
    if(canonical.size() > 1) return invalid("merge contains conflicting canonical identities");
    if(kind == "case") {
      if(shared.size() != 1 || shared.contains("")) return invalid("case merge requires one shared explicit event identity on every source");
      for(auto name : star)
        if(populated.contains(name) && text::strip(str(entry, name)).empty()) return invalid("case merge dropped a populated STAR field");
    } else
      for(auto name : star)
        if(present(field(entry, name))) return invalid("fact merge contains case fields");
  }
  if(!coverage || assigned.size() != docs.size()) return invalid("every primary member must be accounted for exactly once");
  if(action == Action::validate) return {Status::ok, {}};
  auto writes = J::array();
  for(auto& merge : merges) {
    auto& refs = merge["source_refs"];
    auto& entry = merge["entry"];
    auto const& first = docs.find(refs.front().get<std::string>())->second;
    if(action == Action::enrich) {
      std::set<std::string> topics, seen;
      std::string text;
      auto extend = [&](J const& item) {
        auto raw = item.find("search_text"), tags = item.find("topics");
        if(raw == item.end() || !raw->is_string() || tags == item.end() || !tags->is_array()) return false;
        auto const& part = raw->get_ref<const std::string&>();
        if(seen.insert(part).second) {
          if(seen.size() > 1) text += '\n';
          text += part;
        }
        for(auto const& tag : *tags) {
          if(!tag.is_string()) return false;
          topics.insert(tag.get<std::string>());
        }
        return true;
      };
      if(!extend(entry)) return invalid("invalid merged retrieval fields");
      for(auto const& key : refs)
        if(!extend(docs.find(key.get<std::string>())->second)) return invalid("invalid source retrieval fields");
      entry["search_text"] = std::move(text);
      entry["topics"] = topics;
      continue;
    }
    auto payloads = J::object();
    J canonical = nullptr;
    uint64_t revision = 0;
    for(auto const& key : refs) {
      auto ref = key.get<std::string>();
      auto const& doc = docs.find(ref)->second;
      auto version = field(doc, "content_revision");
      if(!version.is_number_unsigned() || version.get<uint64_t>() >= uint64_t(INT64_MAX) || !doc.contains("payload"))
        return invalid("invalid Dreaming source revision or payload");
      revision = std::max(revision, version.get<uint64_t>());
      auto binding = field(doc, "canonical_key");
      if(present(binding)) canonical = std::move(binding);
      payloads[ref] = field(doc, "payload");
    }
    J payload = {{"source_refs", refs}, {"source_payloads", std::move(payloads)}};
    if(kind == "case") payload["event_id"] = event(first);
    entry["kind"] = kind;
    entry["scope"] = field(first, "scope");
    entry["task_id"] = field(first, "task_id");
    entry["canonical_key"] = std::move(canonical);
    entry["payload"] = std::move(payload);
    writes.push_back({{"request", std::move(entry)}, {"revision", revision + 1}});
  }
  if(action == Action::writes) return {Status::ok, writes.dump()};
  result["merges"] = std::move(merges);
  return {Status::ok, result.dump()};
}
extern "C" __attribute__((visibility("default"))) const Contract* pal_dreaming_v1() noexcept {
  static constexpr Contract table{1, sizeof(Contract), invoke};
  return &table;
}
}
