#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/model_host_values.hpp"
#include "budget_values.hpp"
#include "left_table.hpp"
#include "replay_guard.hpp"
#include "pal_native/interop/octets/character.hpp"
#include <openssl/sha.h>
#include <array>
#include "pal_native/drain.hpp"
#include <map>
#include "pal_native/variant_access.hpp"
#include <span>

namespace pal::native_v1::model::budget {
inline Reply reply_error(ir::Error error) noexcept {
  auto code = error.kind == ir::ErrorKind::limit ? Code::limit : error.kind == ir::ErrorKind::syntax ? Code::syntax : Code::schema;
  return {code, error.diagnostic};
}

// A fingerprint is an equality receipt, not a wire token. Select exactly
// the existing Python boundary fields; IDs, state, source replay and other
// local metadata do not grant prefix equality.
using Fingerprint = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
struct FingerprintDocument {
  ir::Json proof;
  ir::Result<Fingerprint> digest() const {
    if(auto error = ir::validate_wire_json(&proof)) return *error;
    auto bytes = proof.dump();
    Fingerprint result{};
    if(!SHA256(interop::octets(bytes.data()), bytes.size(), result.data())) return schema("native budget fingerprint unavailable");
    return result;
  }
};
inline ir::Result<Fingerprint> fingerprint(ir::MessageView message) {
  auto encoded = ir::encode_semantic_message(message);
  if(std::holds_alternative<ir::Error>(encoded)) return std::get<ir::Error>(transfer::move(encoded));
  auto value = std::get<0>(transfer::move(encoded));
  ir::Json content;
  if(message.replay) {
    auto* replay = &value.at("replay");
    wire_json::replace(&content, ir::Json::array({std::exchange(replay->at("wire_shape"), {}), std::exchange(replay->at("endpoint_id"), {}),
                                                  std::exchange(replay->at("model_id"), {}), std::exchange(replay->at("payload"), {})}));
  } else wire_json::replace(&content, std::exchange(value.at("parts"), {}));
  auto effort = message.effort_identity();
  ir::Json proof = ir::Json::array({std::exchange(value.at("role"), {}), message.prompt_region == ir::Region::active_dynamic,
                                    message.instruction_scope == ir::Scope::persistent ? "persistent" : "next_user_message", transfer::move(content),
                                    transfer::move(effort)});
  return FingerprintDocument{transfer::move(proof)}.digest();
}
struct Fact {
  Fingerprint identity{};
  Size size;
  bool scoped = false, user = false;
};
inline bool python_equal(ir::Json const* a, ir::Json const* b) noexcept;
struct SegmentFacts;
// Genuine immutable shared lifetime: a boundary may retain these small
// facts after the current recipe has been replaced. It never retains a
// mutable reference or the original message payload.
class Segment;
struct SegmentFacts {
  std::vector<Fact> facts;
  // A stable aggregate references exact immutable per-batch facts instead
  // of duplicating their fingerprints. Only changed L needs to build this.
  std::vector<Segment> pieces;
  std::vector<std::size_t> ends;
  replay::Summary replay;
  Size all, persistent, after_last_user;
  std::optional<std::size_t> last_user;
  std::size_t count() const noexcept { return ends.empty() ? facts.size() : ends.back(); }
  Fact local_fact(std::size_t index) const noexcept;
};
// Only the compact immutable tally is shared. The original messages and
// unpublished recipe never enter this pin.
class Segment {
  flux_foundry::lite_ptr<SegmentFacts const> value_;

public:
  Segment() noexcept = default;
  explicit Segment(SegmentFacts facts) : value_(flux_foundry::in_place, transfer::move(facts)) {}
  explicit operator bool() const noexcept { return bool(value_); }
  SegmentFacts const* operator->() const noexcept { return value_.get(); }
  bool same(Segment const* other) const noexcept { return value_.get() == other->value_.get(); }
};
inline Fact SegmentFacts::local_fact(std::size_t index) const noexcept {
  if(ends.empty()) return facts[index];
  auto i = static_cast<std::size_t>(std::upper_bound(ends.begin(), ends.end(), index) - ends.begin());
  return pieces[i]->local_fact(index - (i ? ends[i - 1] : 0));
}
inline ir::Result<Segment> segment_facts(ir::MessageRange messages) {
  SegmentFacts candidate;
  candidate.facts.reserve(messages.size());
  for(std::size_t i = 0; i < messages.size(); ++i) {
    auto message = messages[static_cast<std::ptrdiff_t>(i)];
    candidate.replay.add(message, python_equal);
    auto measured = measure_message(message);
    if(std::holds_alternative<ir::Error>(measured)) return std::get<ir::Error>(transfer::move(measured));
    auto id = fingerprint(message);
    if(std::holds_alternative<ir::Error>(id)) return std::get<ir::Error>(transfer::move(id));
    Fact fact{std::get<0>(id), std::get<0>(measured), message.instruction_scope == ir::Scope::next_user_message, user_boundary(message)};
    if(sum(&candidate.all, fact.size)) return limit();
    if(!fact.scoped)
      if(sum(&candidate.persistent, fact.size)) return limit();
    if(fact.user) candidate.last_user.emplace(i);
    candidate.facts.push_back(transfer::move(fact));
  }
  for(std::size_t i = 0; i < candidate.facts.size(); ++i) {
    auto const* fact = &candidate.facts[i];
    if(fact->scoped && candidate.last_user && i < *candidate.last_user) continue;
    if(sum(&candidate.after_last_user, fact->size)) return limit();
  }
  Segment result(transfer::move(candidate));
  if(!result) return schema("native budget facts allocation failed");
  return result;
}
// Merge derived facts in message order. Replay route and payload error
// precedence must remain identical to the original segment-by-segment guard.
inline ir::Result<Segment> aggregate_stable(std::vector<Segment> parts) {
  SegmentFacts candidate;
  candidate.pieces.reserve(parts.size());
  candidate.ends.reserve(parts.size());
  std::size_t pos = 0;
  bool payload_issue = false;
  for(auto item : transfer::Drain{transfer::move(parts)}) {

    if(!item) return schema("missing native budget facts");
    if(!item->count()) continue;
    if(item->count() > std::numeric_limits<std::size_t>::max() - pos) return limit();
    if(sum(&candidate.all, item->all)) return limit();
    if(sum(&candidate.persistent, item->persistent)) return limit();
    if(item->last_user) candidate.last_user.emplace(pos + *item->last_user);
    candidate.replay.history.merge(&item->replay.history);
    candidate.replay.efforts.insert(item->replay.efforts.begin(), item->replay.efforts.end());
    for(auto route = item->replay.routes.cbegin(); route != item->replay.routes.cend(); ++route)
      if(std::find(candidate.replay.routes.begin(), candidate.replay.routes.end(), *route) == candidate.replay.routes.end())
        candidate.replay.routes.push_back(*route);
    if(!payload_issue && (item->replay.invalid_payload_window || !item->replay.valid_payload)) {
      candidate.replay.invalid_payload_window = item->replay.invalid_payload_window;
      candidate.replay.valid_payload = item->replay.valid_payload;
      payload_issue = true;
    }
    pos += item->count();
    candidate.pieces.push_back(transfer::move(item));
    candidate.ends.push_back(pos);
  }
  pos = 0;
  for(auto part = candidate.pieces.cbegin(); part != candidate.pieces.cend(); ++part) {
    auto end = pos + (*part)->count();
    auto size = (!candidate.last_user || *candidate.last_user < pos) ? (*part)->all
                : *candidate.last_user >= end                        ? (*part)->persistent
                                                                     : (*part)->after_last_user;
    if(sum(&candidate.after_last_user, size)) return limit();
    pos = end;
  }
  Segment result(transfer::move(candidate));
  if(!result) return schema("native budget facts allocation failed");
  return result;
}
struct Sequence {
  std::vector<Segment> segments;
  std::size_t count = 0;
  ir::Status append(Segment segment) {
    if(!segment) return schema("missing native budget facts");
    if(segment->count() > std::numeric_limits<std::size_t>::max() - count) return limit();
    count += segment->count();
    if(segment->count() != 0) segments.push_back(transfer::move(segment));
    return {};
  }
};
// Exact cached semantic measurement of one admitted request. Recovery
// appends only new segment facts and recomputes scoped visibility.
struct RetainedBudgetContext {
  std::string scope;
  BoundarySelection boundary;
  replay::GuardUse guard;
};
struct RecoveryFacts {
  Sequence sequence;
  Size surface;
  std::size_t start;
  Tokens baseline;
  bool matched, surface_nonempty;
  std::optional<HostRecoveryRules> rules{};
  std::optional<RetainedBudgetContext> context{};
  UsagePrefix usage{};
  std::uint64_t generation_call = 0;
};
inline bool prefix_matches(Sequence const* current, Sequence const* prefix) noexcept {
  if(current->count < prefix->count) return false;
  std::size_t i = 0, j = 0, a = 0, b = 0, remaining = prefix->count;
  while(remaining) {
    auto const* x = &current->segments[i];
    auto const* y = &prefix->segments[j];
    auto n = std::min((*x)->count() - a, (*y)->count() - b);
    if(!x->same(y) || a != b) {
      for(std::size_t k = 0; k < n; ++k)
        if((*x)->local_fact(a + k).identity != (*y)->local_fact(b + k).identity) return false;
    }
    remaining -= n;
    a += n;
    b += n;
    if(a == (*x)->count()) {
      ++i;
      a = 0;
    }
    if(b == (*y)->count()) {
      ++j;
      b = 0;
    }
  }
  return true;
}
inline ir::Result<Size> measure_tail(Sequence const* value, std::size_t start) noexcept {
  if(start > value->count) return schema("invalid native budget tail");
  std::optional<std::size_t> last_user;
  std::size_t pos = 0;
  for(auto part = value->segments.cbegin(); part != value->segments.cend(); ++part) {
    if((*part)->last_user && pos + *(*part)->last_user >= start) last_user.emplace(pos + *(*part)->last_user);
    pos += (*part)->count();
  }
  Size total;
  pos = 0;
  for(auto part = value->segments.cbegin(); part != value->segments.cend(); ++part) {
    auto end = pos + (*part)->count();
    if(end <= start) {
      pos = end;
      continue;
    }
    auto first = start > pos ? start - pos : 0;
    if(first == 0) {
      auto batch = (!last_user || *last_user < pos) ? (*part)->all : *last_user >= end ? (*part)->persistent : (*part)->after_last_user;
      if(sum(&total, batch)) return limit();
    } else {
      for(std::size_t i = first; i < (*part)->count(); ++i) {
        auto item = (*part)->local_fact(i);
        auto const* fact = &item;
        if(fact->scoped && last_user && pos + i < *last_user) continue;
        if(sum(&total, fact->size)) return limit();
      }
    }
    pos = end;
  }
  return total;
}
inline bool native_window(Sequence const* value) noexcept {
  for(auto it = value->segments.cbegin(); it != value->segments.cend(); ++it)
    if((*it)->all.native_window) return true;
  return false;
}
inline Reply guard_semantic_request(ir::RequestRef request, replay::HistoryAdmission admission) {
  if(!request) return {Code::invalid, "missing native semantic request"};
  auto const* policy = &request->policy;
  if(policy->thinking_selection != ir::ThinkingSelection::configured) return {Code::request_feature, "configured thinking policy required"};
  if(policy->thinking_budget_tokens && !admission.manual_budget) return {Code::request_feature, "manual thinking budget not supported"};
  if(policy->reasoning_context && !admission.reasoning_context) return {Code::request_feature, "reasoning context not supported"};
  if(!request->request_instructions.empty() && !admission.root_instructions) return {Code::request_feature, "request-scoped instructions not supported"};
  if(policy->tool_choice != "auto" && policy->tool_choice != "omit" && policy->tool_choice != "required" && policy->tool_choice != "none")
    return {Code::request_feature, "unsupported tool choice"};
  if(policy->tool_choice == "required" && ir::tool_definitions(&request->tools).empty())
    return {Code::request_feature, "required tool choice without definitions"};
  return {};
}
inline Reply guard_replay(Sequence const* sequence, replay::Policy const* policy, bool check_route, bool check_payload,
                          std::optional<replay::HistoryAdmission> history = {}) {
  if(history)
    for(auto segment = sequence->segments.cbegin(); segment != sequence->segments.cend(); ++segment)
      if(auto issue = (*segment)->replay.history.issue(policy, *history); !issue.empty()) return {Code::history_feature, issue};
  if(check_route) {
    for(auto segment = sequence->segments.cbegin(); segment != sequence->segments.cend(); ++segment)
      if((*segment)->replay.effort_issue(policy) != replay::Issue::none) return {Code::effort_binding, "retained effort update route or level"};
    for(auto segment = sequence->segments.cbegin(); segment != sequence->segments.cend(); ++segment) {
      switch((*segment)->replay.route_issue(policy)) {
      case replay::Issue::window_schema:
        return {Code::window_schema, "invalid native compaction window"};
      case replay::Issue::window_origin:
        return {Code::window_origin, "native compaction window origin"};
      case replay::Issue::opaque_binding:
        return {Code::opaque_binding, "opaque continuation route"};
      default:
        break;
      }
    }
  }
  if(check_payload)
    for(auto segment = sequence->segments.cbegin(); segment != sequence->segments.cend(); ++segment) {
      if((*segment)->replay.invalid_payload_window) return {Code::window_schema, "invalid native compaction window"};
      if(!(*segment)->replay.valid_payload) return {Code::replay_payload, "native continuation structural or accepted call inventory mismatch"};
    }
  return {};
}
// Python dict/list equality ignores object key order, and Python numeric
// values compare by value (including booleans). Keep this distinct from the
// repr-based message fingerprint contract.
inline bool number_like(ir::Json const* v) noexcept { return v->is_number() || v->is_boolean(); }
inline bool negative_integer(ir::Json const* v) noexcept {
  return !v->is_boolean() && !v->is_number_unsigned() && v->is_number_integer() && v->get<std::int64_t>() < 0;
}
inline std::uint64_t unsigned_value(ir::Json const* v) noexcept {
  return v->is_boolean()           ? std::uint64_t(v->get<bool>())
         : v->is_number_unsigned() ? v->get<std::uint64_t>()
                                   : static_cast<std::uint64_t>(v->get<std::int64_t>());
}
inline bool floating_integer_equal(double number, ir::Json const* integer) noexcept {
  if(!std::isfinite(number) || std::trunc(number) != number) return false;
  if(negative_integer(&*integer)) return number >= -0x1p63 && number < 0 && static_cast<std::int64_t>(number) == integer->get<std::int64_t>();
  return number >= 0 && number < 0x1p64 && static_cast<std::uint64_t>(number) == unsigned_value(&*integer);
}
inline bool python_equal(ir::Json const* a, ir::Json const* b) noexcept {
  if(a->is_object() && b->is_object()) {
    if(a->size() != b->size()) return false;
    for(auto it = a->begin(); it != a->end(); ++it) {
      auto other = b->find(it.key());
      if(other == b->end() || !python_equal(&*it, &*other)) return false;
    }
    return true;
  }
  if(a->is_array() && b->is_array()) {
    if(a->size() != b->size()) return false;
    for(std::size_t i = 0; i < a->size(); ++i)
      if(!python_equal(&(*a)[i], &(*b)[i])) return false;
    return true;
  }
  if(number_like(&*a) && number_like(&*b)) {
    if(a->is_number_float() && b->is_number_float()) return a->get<double>() == b->get<double>();
    if(a->is_number_float()) return floating_integer_equal(a->get<double>(), b);
    if(b->is_number_float()) return floating_integer_equal(b->get<double>(), a);
    if(negative_integer(&*a) || negative_integer(&*b))
      return negative_integer(&*a) && negative_integer(&*b) && a->get<std::int64_t>() == b->get<std::int64_t>();
    return unsigned_value(&*a) == unsigned_value(&*b);
  }
  return a->type() == b->type() && *a == *b;
}
inline bool tools_equal(std::span<ir::ToolDefinition const> a, std::span<ir::ToolDefinition const> b) noexcept {
  if(a.size() != b.size()) return false;
  for(std::size_t i = 0; i < a.size(); ++i)
    if(a[i].name != b[i].name || a[i].description != b[i].description || !python_equal(&a[i].input_schema, &b[i].input_schema)) return false;
  return true;
}

struct PolicyPartition {
  std::string tool_choice;
  std::optional<ir::Thinking> thinking;
  std::optional<std::uint64_t> thinking_budget;
  friend auto operator<=>(PolicyPartition, PolicyPartition) = default;
};
inline PolicyPartition partition(ir::Policy const* policy) { return {policy->tool_choice, policy->thinking_level, policy->thinking_budget_tokens}; }
struct ProfileBoundary {
  BoundaryProfile profile;
  PolicyPartition policy;
  friend auto operator<=>(ProfileBoundary, ProfileBoundary) = default;
};
using BoundaryIdentity = std::variant<std::string, ProfileBoundary>;
template <class Variant> inline bool boundary_empty(Variant const* value) noexcept {
  auto* legacy = std::get_if<std::string>(value);
  return legacy && legacy->empty();
}
inline bool valid_boundary(BoundarySelection const* value) noexcept {
  if(auto* legacy = std::get_if<std::string>(value)) return legacy->size() <= 4096;
  auto const* profile = &std::get<BoundaryProfile>(*value);
  return profile->generation && profile->configuration.size() == 64 && std::all_of(profile->configuration.begin(), profile->configuration.end(), [](char ch) {
           return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
         });
}
inline ir::Result<BoundaryIdentity> resolve_boundary(BoundarySelection selection, PolicyPartition policy) {
  if(std::holds_alternative<std::string>(selection)) return BoundaryIdentity(std::get<std::string>(transfer::move(selection)));
  if(policy.tool_choice.size() > 4096) return schema("invalid native budget tool partition");
  return BoundaryIdentity(ProfileBoundary{std::get<BoundaryProfile>(transfer::move(selection)), transfer::move(policy)});
}
struct UsageFacts {
  LeftKey key;
  Sequence prefix;
  ir::ToolBatch tools;
  std::optional<ir::ReasoningContext> reasoning;
  std::string instructions;
  PolicyPartition policy;
  std::optional<replay::CatalogBinding> catalogue{};
};
class Book {
  struct Stable {
    ir::MessageBatch::Identity source;
    Segment facts;
  };
  using StablePieces = std::vector<std::pair<ir::MessageSlice::Identity, Segment>>;
  struct Recipe {
    std::string preamble_bytes;
    Segment preamble;
    flux_foundry::lite_ptr<const StablePieces> stable;
    std::optional<ir::StableBatchList::Identity> stable_identity;
    Segment stable_aggregate;
    std::optional<Stable> active;
    std::optional<ir::FrozenInput::Identity> active_identity;
    flux_foundry::lite_ptr<StablePieces const> active_slices;
    std::uint64_t ordinal = 0;
  };
  struct BoundaryKey {
    LeftKey key;
    BoundaryIdentity identity;
    friend auto operator<=>(BoundaryKey, BoundaryKey) = default;
  };
  struct Boundary {
    Sequence prefix;
    ir::ToolBatch tools;
    std::optional<ir::ReasoningContext> reasoning;
    std::string instructions;
    std::uint64_t tokens = 0, ordinal = 0;
  };
  struct Prepared {
    Recipe recipe;
    Sequence sequence;
    ir::RequestRef request;
    bool frozen_tools;
    BoundaryIdentity boundary;
    std::size_t stable_prepared = 0;
    Reply guard(replay::Policy const* policy, bool route, bool payload, std::optional<replay::HistoryAdmission> history) const {
      return guard_replay(&sequence, policy, route, payload, history);
    }
    ir::Result<Size> tail(std::size_t start) const { return measure_tail(&sequence, start); }
  };
  struct StableDraft {
    StablePieces pieces;
    ir::Status append(ir::MessageSlice::View slice, Prepared* value, Recipe const* prior, bool aggregate) {
      auto i = pieces.size();
      Segment facts;
      if(prior && prior->stable && i < prior->stable->size() && (*prior->stable)[i].first.matches(slice)) std::exchange(facts, (*prior->stable)[i].second);
      else {
        auto built = segment_facts(slice.messages());
        if(std::holds_alternative<ir::Error>(built)) return std::get<ir::Error>(transfer::move(built));
        std::exchange(facts, std::get<0>(transfer::move(built)));
        if(slice.messages().size() > std::numeric_limits<std::size_t>::max() - value->stable_prepared) return limit();
        value->stable_prepared += slice.messages().size();
      }
      if(!aggregate)
        if(auto error = value->sequence.append(facts)) return error;
      pieces.emplace_back(slice.identity(), transfer::move(facts));
      return {};
    }
    ir::Result<Segment> combine() const {
      std::vector<Segment> parts;
      parts.reserve(pieces.size());
      for(auto piece = pieces.cbegin(); piece != pieces.cend(); ++piece) parts.push_back(piece->second);
      return aggregate_stable(transfer::move(parts));
    }
  };
  std::map<LeftKey, Recipe> recipes_;
  std::map<BoundaryKey, Boundary> boundaries_;
  ir::ToolBatch sized_tools_{};
  ir::MessageBatch empty_suffix_{}; // Reused immutable empty authored suffix on this owner.
  Size tool_size_{};
  std::size_t capacity_;
  std::uint64_t ordinal_ = 1;
  static bool valid(Input const* input) noexcept {
    return !input->key.endpoint.empty() && input->key.endpoint.size() <= 512 && input->key.scope.size() <= 512 && valid_boundary(&input->boundary) &&
           (!input->key.scope.empty() || boundary_empty(&input->boundary)) && input->stable.size() <= 4096;
  }
  template <class Map> void evict(Map* values) {
    if(values->size() < capacity_) return;
    auto entries = *values | std::views::values;
    auto old = std::ranges::min_element(entries, {}, &Map::mapped_type::ordinal);
    values->erase(old.base());
  }
  ir::Result<ir::RequestRef> assemble_surface(Surface surface, ir::ToolBatch tools, std::vector<replay::MessageSlot> slots) {
    ir::MessageBatch messages;
    if(surface.suffix.empty()) {
      if(!slots.empty()) return schema("message slots without authored suffix");
      if(!empty_suffix_) {
        auto empty = ir::NativeValues::seal_messages({});
        if(std::holds_alternative<ir::Error>(empty)) return std::get<ir::Error>(transfer::move(empty));
        std::exchange(empty_suffix_, std::get<0>(transfer::move(empty)));
      }
      std::exchange(messages, empty_suffix_);
    } else {
      auto parsed = ir::parse_json(surface.suffix);
      if(std::holds_alternative<ir::Error>(parsed)) return std::get<ir::Error>(transfer::move(parsed));
      auto suffix = std::get<0>(transfer::move(parsed));
      auto decoded = replay::decode_message_slots(transfer::move(suffix), transfer::move(slots));
      if(std::holds_alternative<ir::Error>(decoded)) return std::get<ir::Error>(transfer::move(decoded));
      std::exchange(messages, std::get<0>(transfer::move(decoded)));
    }
    return ir::NativeValues::seal_request({transfer::move(messages), transfer::move(tools), std::exchange(surface.policy, {}),
                                           std::exchange(surface.model_hint, {}), std::exchange(surface.logical_scope_id, {}),
                                           transfer::move(surface).request_instructions});
  }
  ir::Result<Prepared> prepare(Input input, ir::RequestRef retained = {}) {
    if(!valid(&input)) return schema("invalid native budget identity");
    Prepared value;
    if(retained) {
      if(retained->left || !input.right.empty() || input.surface || input.right_batch || !input.stable.empty() ||
         retained->frozen_input != input.frozen_input || retained->active_input != input.active_input)
        return schema("invalid native prepared budget input");
      std::exchange(value.request, transfer::move(retained));
      value.frozen_tools = true;
    } else if(input.surface) {
      if(!input.right.empty() || input.resolved_policy) return schema("conflicting typed and legacy request surface");
      value.frozen_tools = bool(input.frozen_tools);
      auto assembled =
          assemble_surface(*std::exchange(input.surface, std::nullopt), std::exchange(input.frozen_tools, {}), std::exchange(input.message_slots, {}));
      if(std::holds_alternative<ir::Error>(assembled)) return std::get<ir::Error>(transfer::move(assembled));
      std::exchange(value.request, std::get<0>(transfer::move(assembled)));
    } else {
      value.frozen_tools = bool(input.frozen_tools);
      auto right = replay::decode_request_envelope(input.right, std::exchange(input.message_slots, {}), {}, std::exchange(input.frozen_tools, {}), {},
                                                   input.resolved_policy);
      if(std::holds_alternative<ir::Error>(right)) return std::get<ir::Error>(transfer::move(right));
      std::exchange(value.request, std::get<0>(transfer::move(right)));
    }
    auto identity = resolve_boundary(std::exchange(input.boundary, {}), partition(&value.request->policy));
    if(std::holds_alternative<ir::Error>(identity)) return std::get<ir::Error>(transfer::move(identity));
    transfer::install(&value.boundary, std::get<0>(transfer::move(identity)));
    return RecipeBuilder{transfer::move(value)}.prepare(transfer::move(input), &recipes_);
  }
  struct RecipeBuilder {
    Prepared value;
    ir::Result<Prepared> prepare(Input input, std::map<LeftKey, Recipe> const* recipes) {
      auto previous = recipes->find(input.key);
      auto* recipe = &value.recipe;
      recipe->preamble_bytes.assign(std::exchange(input.preamble, {}));
      if(previous != recipes->end() && previous->second.preamble_bytes == recipe->preamble_bytes) std::exchange(recipe->preamble, previous->second.preamble);
      else {
        auto p = ir::parse_json(recipe->preamble_bytes);
        if(std::holds_alternative<ir::Error>(p)) return std::get<ir::Error>(transfer::move(p));
        auto batch = ir::decode_messages(std::get<0>(transfer::move(p)));
        if(std::holds_alternative<ir::Error>(batch)) return std::get<ir::Error>(transfer::move(batch));
        auto source = std::get<0>(transfer::move(batch));
        auto facts = segment_facts(ir::MessageRange(source));
        if(std::holds_alternative<ir::Error>(facts)) return std::get<ir::Error>(transfer::move(facts));
        std::exchange(recipe->preamble, std::get<0>(transfer::move(facts)));
        value.stable_prepared = source->size();
      }
      if(auto error = value.sequence.append(recipe->preamble)) return *error;
      if(input.frozen_input && (input.right_batch || !input.stable.empty())) return schema("conflicting detached budget prefix");
      if(input.active_input && input.right_batch) return schema("conflicting native active budget inputs");
      auto* prior = previous == recipes->end() ? nullptr : &previous->second;
      if(prior && prior->stable_identity && prior->stable_identity->matches(&input.stable) && !input.frozen_input) {
        std::exchange(recipe->stable_identity, prior->stable_identity);
        std::exchange(recipe->stable, prior->stable);
        std::exchange(recipe->stable_aggregate, prior->stable_aggregate);
        if(auto error = value.sequence.append(recipe->stable_aggregate)) return *error;
      } else {
        StableDraft draft;
        draft.pieces.reserve(input.stable.size() + (input.frozen_input ? input.frozen_input->slices().size() : 0));
        const bool aggregate = input.stable.has_series() && !input.frozen_input;
        for(std::size_t i = 0; i < input.stable.size(); ++i) {
          auto source = input.stable[i];
          if(!source) return schema("missing native budget stable pin");
          auto range = ir::MessageSlice::select(source, 0, source->size());
          if(std::holds_alternative<ir::Error>(range)) return std::get<ir::Error>(transfer::move(range));
          if(auto error = draft.append(std::get<ir::MessageSlice>(range).view(), &value, prior, aggregate)) return *error;
        }
        if(input.frozen_input)
          for(auto slice : input.frozen_input->slices())
            if(auto error = draft.append(slice, &value, prior, aggregate)) return *error;
        if(aggregate) {
          auto combined = draft.combine();
          if(std::holds_alternative<ir::Error>(combined)) return std::get<ir::Error>(transfer::move(combined));
          std::exchange(recipe->stable_aggregate, std::get<0>(transfer::move(combined)));
          std::exchange(recipe->stable_identity, input.stable.identity());
          if(auto error = value.sequence.append(recipe->stable_aggregate)) return *error;
        }
        auto frozen = flux_foundry::make_lite_ptr<const StablePieces>(transfer::move(draft).pieces);
        if(!frozen) return schema("native budget pieces allocation failed");
        recipe->stable.swap(frozen);
      }
      // The owner-issued active value is already a sealed native segment.
      // Keep its facts by exact pin identity; never merge it into the authored
      // suffix or re-fingerprint it for the same request/usage boundary.
      if(input.right_batch) {
        auto source = std::exchange(input.right_batch, {});
        Segment facts;
        if(previous != recipes->end() && previous->second.active && previous->second.active->source.matches(source))
          std::exchange(facts, previous->second.active->facts);
        else {
          for(auto message = source->begin(); message != source->end(); ++message)
            for(auto part = message->parts.cbegin(); part != message->parts.cend(); ++part)
              if(std::holds_alternative<ir::ArtifactRef>(*part)) return schema("unresolved artifact at request boundary");
          auto built = segment_facts(ir::MessageRange(source));
          if(std::holds_alternative<ir::Error>(built)) return std::get<ir::Error>(transfer::move(built));
          std::exchange(facts, std::get<0>(transfer::move(built)));
        }
        if(auto error = value.sequence.append(facts)) return *error;
        recipe->active.emplace(Stable{source.identity(), transfer::move(facts)});
      }
      if(input.active_input) {
        auto pin = input.active_input.pin();
        if(prior && prior->active_identity && prior->active_identity->matches(pin) && prior->active_slices) {
          std::exchange(recipe->active_identity, prior->active_identity);
          std::exchange(recipe->active_slices, prior->active_slices);
        } else {
          StablePieces pieces;
          pieces.reserve(input.active_input->slices().size());
          for(auto slice : input.active_input->slices()) {
            Segment facts;
            if(prior && prior->active_slices) {
              auto const* prior_pieces = &*prior->active_slices;

              if(pieces.size() < prior_pieces->size() && (*prior_pieces)[pieces.size()].first.matches(slice))
                std::exchange(facts, (*prior_pieces)[pieces.size()].second);
              else {
                auto found = prior_pieces->begin();
                while(found != prior_pieces->end() && !found->first.matches(slice)) ++found;
                if(found != prior_pieces->end()) std::exchange(facts, found->second);
              }
            }
            if(!facts) {
              auto built = segment_facts(slice.messages());
              if(std::holds_alternative<ir::Error>(built)) return std::get<ir::Error>(transfer::move(built));
              std::exchange(facts, std::get<0>(transfer::move(built)));
            }
            pieces.emplace_back(slice.identity(), transfer::move(facts));
          }
          recipe->active_identity.emplace(pin.identity());
          auto frozen = flux_foundry::make_lite_ptr<StablePieces const>(transfer::move(pieces));
          if(!frozen) return schema("native budget pieces allocation failed");
          recipe->active_slices.swap(frozen);
        }
        for(auto part = (*recipe->active_slices).cbegin(); part != (*recipe->active_slices).cend(); ++part)
          if(auto error = value.sequence.append(part->second)) return *error;
      }
      if(!value.request->messages->empty()) {
        auto facts = segment_facts(ir::MessageRange(value.request->messages));
        if(std::holds_alternative<ir::Error>(facts)) return std::get<ir::Error>(transfer::move(facts));
        if(auto error = value.sequence.append(std::get<0>(transfer::move(facts)))) return *error;
      }
      return std::exchange(value, {});
    }
  };
  ir::Result<Size> measure_surface(ir::RequestRef request, bool frozen, bool matched, std::string_view instructions) {
    if(matched) return measure_tools({}, instructions);
    auto tools = ir::tool_definitions(&request->tools);
    if(!frozen) return measure_tools(tools, instructions);
    auto result = measure_tools({}, instructions);
    if(std::holds_alternative<ir::Error>(result)) return std::get<ir::Error>(transfer::move(result));
    if(sized_tools_ != request->tools) {
      auto measured = measure_tools(tools, {});
      if(std::holds_alternative<ir::Error>(measured)) return std::get<ir::Error>(transfer::move(measured));
      std::exchange(tool_size_, std::get<Size>(measured));
      std::exchange(sized_tools_, request->tools);
    }
    if(sum(&(std::get<Size>(result)), tool_size_)) return limit();
    return result;
  }
  void commit_recipe(LeftKey key, Recipe recipe) {
    if(key.scope.empty()) return;
    auto found = recipes_.find(key);
    if(found != recipes_.end()) recipe.ordinal = found->second.ordinal;
    else {
      evict(&recipes_);
      recipe.ordinal = ordinal_++;
    }
    recipes_.insert_or_assign(transfer::move(key), transfer::move(recipe));
  }

public:
  explicit Book(std::size_t capacity = 256) : capacity_(std::max<std::size_t>(1, capacity)) {}
  Reply measure(Input input) { return measure_request(transfer::move(input)).reply; }
  MeasuredRequest measure_request(Input input, bool retain_usage = false, ir::RequestRef retained = {}, bool retain_recovery = false,
                                  std::optional<HostRecoveryRules> rules = {}) {
    auto active = input.active_input;
    auto generation_call = input.generation_call;
    if(ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2) return {Code::limit, "native budget ordinal exhausted"};
    auto key = input.key;
    // Keep the owning guard separate from the request consumed by prepare.
    auto guard_request = std::exchange(input.replay_policy, {});
    std::optional<replay::LegacyGuard> decoded_policy;
    replay::Policy const* policy = nullptr;
    bool check_route = false, check_payload = false;
    std::optional<replay::HistoryAdmission> history;
    if(auto* encoded = std::get_if<std::string>(&guard_request)) {
      if(!encoded->empty()) {
        auto decoded = replay::decode_policy(*encoded);
        if(std::holds_alternative<ir::Error>(decoded)) return MeasuredRequest(reply_error(std::get<ir::Error>(transfer::move(decoded))));
        decoded_policy.emplace(std::get<0>(transfer::move(decoded)));
        policy = &decoded_policy->policy;
        check_route = decoded_policy->check_route;
        check_payload = decoded_policy->check_payload;
      }
    } else {
      auto const* guard = &std::get<replay::GuardUse>(guard_request);
      if(!guard->pin.valid()) return {Code::invalid, "invalid native replay policy pin"};
      policy = guard->pin.policy();
      check_route = guard->check_route;
      check_payload = guard->check_payload;
      std::exchange(history, guard->history);
    }
    if(policy && policy->target.endpoint != key.endpoint) return {Code::invalid, "native replay policy endpoint mismatch"};
    std::optional<RetainedBudgetContext> context;
    if(retain_recovery) {
      if(auto* guard = std::get_if<replay::GuardUse>(&guard_request); guard && guard->pin.policy()->catalog)
        context.emplace(RetainedBudgetContext{key.scope, input.boundary, *guard});
    }
    auto prepared = prepare(transfer::move(input), transfer::move(retained));
    if(std::holds_alternative<ir::Error>(prepared)) return MeasuredRequest(reply_error(std::get<ir::Error>(transfer::move(prepared))));
    auto value = std::get<0>(transfer::move(prepared));
    if(history) {
      auto guard = guard_semantic_request(value.request, *history);
      if(!guard) return {guard.code, guard.diagnostic};
    }
    if(policy) {
      auto guard = value.guard(policy, check_route, check_payload, history);
      if(!guard) return {guard.code, guard.diagnostic};
    }
    BoundaryKey bk{key, std::exchange(value.boundary, {})};
    auto found = boundaries_.find(bk);
    bool matched =
        !boundary_empty(&bk.identity) && found != boundaries_.end() && found->second.reasoning == value.request->policy.reasoning_context &&
        (found->second.tools == value.request->tools || tools_equal(ir::tool_definitions(&found->second.tools), ir::tool_definitions(&value.request->tools))) &&
        prefix_matches(&value.sequence, &found->second.prefix);
    auto start = matched ? found->second.prefix.count : 0;
    auto measured = value.tail(start);
    if(std::holds_alternative<ir::Error>(measured)) return MeasuredRequest(reply_error(std::get<ir::Error>(transfer::move(measured))));
    auto size = std::get<0>(measured);
    auto instructions = matched && found->second.instructions == value.request->request_instructions ? std::string_view{}
                                                                                                     : std::string_view(value.request->request_instructions);
    auto extra = measure_surface(value.request, value.frozen_tools, matched, instructions);
    if(std::holds_alternative<ir::Error>(extra)) return MeasuredRequest(reply_error(std::get<ir::Error>(transfer::move(extra))));
    if(sum(&size, std::get<0>(extra))) return MeasuredRequest(reply_error(limit()));
    auto tokens =
        token_count(size, start < value.sequence.count || (!matched && !ir::tool_definitions(&value.request->tools).empty()) || !instructions.empty());
    if(std::holds_alternative<ir::Error>(tokens)) return MeasuredRequest(reply_error(std::get<ir::Error>(transfer::move(tokens))));
    auto growth = std::get<0>(tokens);
    auto baseline = matched ? found->second.tokens : 0;
    auto estimate = growth;
    if(!add(&estimate, baseline)) return MeasuredRequest(reply_error(limit()));
    auto result = Reply{Code::ok, {}, estimate, growth, baseline, matched, size.image, native_window(&value.sequence), value.stable_prepared};
    UsagePrefix prefix;
    if(retain_usage && !boundary_empty(&bk.identity)) {
      std::exchange(prefix, UsagePrefix::make(UsageFacts{key, retain_recovery ? value.sequence : std::exchange(value.sequence, {}), value.request->tools,
                                                         value.request->policy.reasoning_context, value.request->request_instructions,
                                                         partition(&value.request->policy), policy ? policy->catalog : std::nullopt}));
    }
    RecoveryFactsRef recovery;
    if(retain_recovery) {
      const bool catalogue = context.has_value();
      std::exchange(recovery,
                    RecoveryFactsRef::make(RecoveryFacts{std::exchange(value.sequence, {}), std::get<Size>(extra), start, baseline, matched,
                                                         (!matched && !ir::tool_definitions(&value.request->tools).empty()) || !instructions.empty(), rules,
                                                         transfer::move(context), catalogue ? std::exchange(prefix, {}) : UsagePrefix{}, generation_call}));
    }
    commit_recipe(transfer::move(key), std::exchange(value.recipe, {}));
    return MeasuredRequest{
        result, transfer::move(value).request, transfer::move(bk).key.endpoint, transfer::move(prefix), transfer::move(active), transfer::move(recovery)};
  }
  Reply remember(Remember input) {
    if(boundary_empty(&input.input.boundary) || input.input.key.scope.empty()) return {Code::invalid, "missing native budget boundary"};
    if(ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2) return {Code::limit, "native budget ordinal exhausted"};
    auto key = input.input.key;
    auto prepared = prepare(std::exchange(input.input, {}));
    if(std::holds_alternative<ir::Error>(prepared)) return reply_error(std::get<ir::Error>(transfer::move(prepared)));
    auto value = std::get<0>(transfer::move(prepared));
    BoundaryKey bk{key, std::exchange(value.boundary, {})};
    Boundary candidate{std::exchange(value.sequence, {}),   value.request->tools, value.request->policy.reasoning_context,
                       value.request->request_instructions, input.tokens,         0};
    auto reply = finish_usage(transfer::move(bk), transfer::move(candidate), std::exchange(input.response, {}), std::exchange(input.response_pin, {}));
    if(reply) {
      commit_recipe(transfer::move(key), std::exchange(value.recipe, {}));
      reply.prepared_stable = value.stable_prepared;
    }
    return reply;
  }
  Reply remember_usage(RememberUsage input) {
    if(!input.prefix || boundary_empty(&input.boundary) || !valid_boundary(&input.boundary)) return {Code::invalid, "invalid measured usage boundary"};
    if(ordinal_ >= std::numeric_limits<std::uint64_t>::max() - 2) return {Code::limit, "native budget ordinal exhausted"};
    auto const* p = &*input.prefix.get();
    auto identity = resolve_boundary(std::exchange(input.boundary, {}), p->policy);
    if(std::holds_alternative<ir::Error>(identity)) return reply_error(std::get<ir::Error>(transfer::move(identity)));
    return finish_usage({p->key, std::get<0>(transfer::move(identity))}, {p->prefix, p->tools, p->reasoning, p->instructions, input.tokens, 0},
                        std::exchange(input.response, {}), std::exchange(input.response_pin, {}));
  }

private:
  Reply finish_usage(BoundaryKey bk, Boundary boundary, std::string response, ir::ResponseRef pin) {
    std::optional<ir::Message> legacy;
    if(!pin) {
      auto parsed = ir::parse_json(response);
      if(std::holds_alternative<ir::Error>(parsed)) return reply_error(std::get<ir::Error>(transfer::move(parsed)));
      auto message = ir::decode_message(std::get<0>(transfer::move(parsed)));
      if(std::holds_alternative<ir::Error>(message)) return reply_error(std::get<ir::Error>(transfer::move(message)));
      legacy.emplace(std::get<0>(transfer::move(message)));
    }
    // A native terminal is already a sealed semantic value. The usage
    // boundary consumes it directly and does not cross the JSON edge.
    auto const* message = &(pin ? pin->message : *legacy);
    auto facts = segment_facts(ir::MessageRange(std::span<ir::Message const>(message, 1)));
    if(std::holds_alternative<ir::Error>(facts)) return reply_error(std::get<ir::Error>(transfer::move(facts)));
    if(auto error = boundary.prefix.append(std::get<0>(transfer::move(facts)))) return reply_error(*error);
    auto found = boundaries_.find(bk);
    if(found != boundaries_.end()) boundary.ordinal = found->second.ordinal;
    else {
      evict(&boundaries_);
      boundary.ordinal = ordinal_++;
    }
    boundaries_.insert_or_assign(transfer::move(bk), transfer::move(boundary));
    return {Code::ok};
  }

public:
  void erase_endpoint(std::string_view endpoint) {
    for(auto i = recipes_.begin(); i != recipes_.end();)
      if(i->first.endpoint == endpoint) recipes_.erase(i++);
      else ++i;
    for(auto i = boundaries_.begin(); i != boundaries_.end();)
      if(i->first.key.endpoint == endpoint) boundaries_.erase(i++);
      else ++i;
  }
  void retain(std::set<std::string, std::less<>> const* endpoints) {
    for(auto i = recipes_.begin(); i != recipes_.end();)
      if(!endpoints->contains(i->first.endpoint)) recipes_.erase(i++);
      else ++i;
    for(auto i = boundaries_.begin(); i != boundaries_.end();)
      if(!endpoints->contains(i->first.key.endpoint)) boundaries_.erase(i++);
      else ++i;
  }
  void clear() {
    std::exchange(sized_tools_, {});
    recipes_.clear();
    boundaries_.clear();
  }
};
}
