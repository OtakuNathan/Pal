#pragma once
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "IR no-exceptions target compiled with exceptions enabled"
#endif
#include "pal_native/ir_ref.hpp"
#include "pal_native/tool_effect.hpp"
#include <nlohmann/json.hpp>
#include <lease/lease.hpp>
#if defined(PAL_NATIVE_REQUIRE_LEASE_CHECKS) && !LSE_ACCESS_CHECKING
#error "Lease checking requested but the pinned header disabled it"
#endif
#include <type_traits>
#include <utility>
#include <cstdint>
#include <memory>
#include <cstring>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <span>
#include <variant>
#include <vector>

namespace pal::native_v1::ir {
// Extension fields retain JSON order; the semantic IR itself is not a JSON
// tree. New provider shapes are open identities, not resident enum changes.
using Json = nlohmann::ordered_json;
enum class ErrorKind { syntax, limit, schema };
struct Error {
  ErrorKind kind;
  // Static, payload-free diagnostic; safe to report across a boundary.
  std::string_view diagnostic;
};
template <class T> using Result = std::variant<T, Error>;
using Status = std::optional<Error>; // empty only means a successful validation

struct ShapeId {
  std::string value;
};
enum class Role { system, developer, user, assistant, tool };
enum class State { in_progress, complete, incomplete };
enum class Scope { persistent, next_user_message };
enum class Region { unspecified, stable_system, settled_history, active_input, active_history, active_dynamic };
enum class Thinking { off, minimal, low, medium, high, xhigh, max };
enum class ThinkingSelection { configured, lowest_supported };
enum class ReasoningContext { automatic, current_turn, all_turns };
struct Text {
  std::string text;
};
struct Image {
  std::string source;
  std::optional<std::string> media_type;
};
struct ArtifactRef {
  std::string artifact_id, kind, file_name, summary, status;
  std::vector<std::string> available_actions;
};
struct Reasoning {
  std::string text;
  bool redacted = false;
};
struct ToolCall {
  std::string call_id, name;
  Json arguments = Json::object();
};
struct SnapshotRef {
  std::string snapshot_id, path, digest;
  std::uint64_t size_bytes;
  std::string origin_call_id, coverage;
};
struct ToolResult {
  std::string call_id, name, content;
  bool ok = true;
  std::string status = "ok";
  std::optional<Json> structured, context_delivery;
  std::string replay_result_ref;
  std::vector<SnapshotRef> snapshot_refs;
  std::optional<Effect> effect;
};
using Part = std::variant<Text, Image, ArtifactRef, Reasoning, ToolCall, ToolResult>;
struct Replay {
  ShapeId shape;
  std::string endpoint_id, model_id;
  Json payload = Json::object();
  std::optional<Json> source_payload;
};
struct Message {
  Role role = Role::user;
  std::vector<Part> parts;
  std::string message_id;
  State state = State::complete;
  std::string semantic_kind;
  Region prompt_region = Region::unspecified;
  std::optional<Replay> replay;
  Json metadata = Json::object();
  Scope instruction_scope = Scope::persistent;
};
struct ToolDefinition {
  std::string name, description;
  Json input_schema = Json::object();
};
using ToolBatch = Ref<std::vector<ToolDefinition>>;
struct Policy {
  std::uint64_t max_output_tokens = 0;
  std::optional<double> temperature;
  std::optional<Thinking> thinking_level;
  std::optional<std::uint64_t> thinking_budget_tokens;
  std::string tool_choice = "auto";
  ThinkingSelection thinking_selection = ThinkingSelection::configured;
  std::optional<ReasoningContext> reasoning_context;
};
// Pin a sealed native batch. A reserve hint is a message-count hint, never
// authority to exceed actual context/byte limits or to mutate shared history.
using MessageBatch = Ref<std::vector<Message>>;
class MessageSlice {
  MessageBatch batch_;
  std::size_t first_, count_;
  MessageSlice(MessageBatch batch, std::size_t first, std::size_t count) noexcept : batch_(std::move(batch)), first_(first), count_(count) {}

public:
  class Identity {
    MessageBatch::Identity batch_;
    std::size_t first_, count_;
    explicit Identity(MessageSlice const& slice) noexcept : batch_(slice.batch_.identity()), first_(slice.first_), count_(slice.count_) {}
    friend class MessageSlice;

  public:
    [[nodiscard]] bool matches(MessageSlice const& slice) const noexcept {
      return first_ == slice.first_ && count_ == slice.count_ && batch_.matches(slice.batch_);
    }
  };
  [[nodiscard]] Identity identity() const noexcept { return Identity(*this); }
  [[nodiscard]] static Result<MessageSlice> select(MessageBatch const& batch, std::size_t first, std::size_t count) {
    if(!batch || first > batch->size() || count > batch->size() - first) return Error{ErrorKind::schema, "invalid frozen input range"};
    return MessageSlice(batch, first, count);
  }
  [[nodiscard]] bool extend(MessageBatch const& owner, std::size_t index) noexcept {
    if(!batch_ || owner != batch_ || index != first_ + count_ || index >= batch_->size()) return false;
    ++count_;
    return true;
  }
  [[nodiscard]] explicit operator bool() const noexcept { return bool(batch_); }
  [[nodiscard]] std::span<Message const> messages() const noexcept {
    return batch_ ? std::span<Message const>(*batch_).subspan(first_, count_) : std::span<Message const>();
  }
  bool operator==(MessageSlice const&) const = default;
};
struct MessageSlices {
  std::vector<MessageSlice> slices;
  std::size_t count;
};
using FrozenInput = Ref<MessageSlices>;
// Provider-neutral semantic assistant fragments. These are immutable
// detached values, not transport state or execution authority.
enum class AssistantItemKind { message, reasoning, tool_call, unknown };
struct AssistantItemCommit {
  std::string item_id;
  AssistantItemKind kind;
  std::optional<std::string> tool_call_id;
};
using AssistantDelta = std::variant<Text, Reasoning, ToolCall, AssistantItemCommit>;
using AssistantDeltaRef = Ref<AssistantDelta>;
// Persistent immutable preview prefix. Binary carry merges leaves into a
// balanced tree, so one receipt pins O(log n) roots, not a cumulative copy
// of text or an unbounded recursively destroyed linked chain.
struct AssistantPreviewNode {
  std::size_t count;
  AssistantDeltaRef delta;
  std::shared_ptr<const AssistantPreviewNode> left, right;
};
enum class PreviewPartKind { none, text, reasoning, tool };
struct AssistantPreview {
  std::vector<std::shared_ptr<const AssistantPreviewNode>> roots;
  std::uint64_t sequence = 0;
  std::size_t part_count = 0;
  bool has_tool_calls = false;
  PreviewPartKind last = PreviewPartKind::none;
  bool last_redacted = false;
};
using AssistantPreviewRef = Ref<AssistantPreview>;
// Derived, immutable projection view from the history owner. The stamp
// identifies the owner's cut; object identity, not a caller-supplied stamp,
// is the proof that already encoded wire bytes still belong to this value.
struct LeftStamp {
  std::string incarnation, cut_id;
  std::uint64_t cut_revision = 0, left_generation = 0;
};
struct FrozenLeft;
using FrozenLeftRef = Ref<FrozenLeft>;
struct FrozenLeftData {
  LeftStamp stamp;
  FrozenLeftRef parent;
  MessageBatch segment;
  std::size_t message_count, depth;
};
class FrozenLeft final {
  const FrozenLeftData data_;
  lease::access::shared_access<FrozenLeftData const> read_;

public:
  explicit FrozenLeft(FrozenLeftData data) : data_(std::move(data)), read_(lease::access::make_ro(data_)) {}
  FrozenLeft(FrozenLeft const&) = delete;
  FrozenLeft& operator=(FrozenLeft const&) = delete;
  // Borrow only on the owner loop. The enclosing Ref pins the stable
  // referent; Lease expresses access, not lifetime. Do not escape a view.
  template <class F> auto read(F&& fn) const {
    using Result = std::invoke_result_t<F, FrozenLeftData const&>;
    static_assert(std::is_void_v<Result> || std::is_integral_v<Result> || std::is_same_v<Result, FrozenLeftRef> || std::is_same_v<Result, MessageBatch> ||
                      std::is_same_v<Result, LeftStamp>,
                  "frozen read returns only owning/scalar values, not a borrowed view");
    auto ro = read_;
    return ro.read(std::forward<F>(fn));
  }
};
struct Request {
  MessageBatch messages;
  std::vector<ToolDefinition> tools;
  Policy policy;
  std::optional<std::string> model_hint;
  std::string logical_scope_id;
  Json metadata = Json::object();
  std::string request_instructions;
  // If present, messages is the mutable/current R projection only.
  // The sealed L chain is not rescanned at the request boundary.
  FrozenLeftRef left = {};
  FrozenInput frozen_input{}; // Detached operation prefix, independent of generation promotion.
  bool has_prefix() const noexcept { return bool(left) || bool(frozen_input); }
};
using RequestRef = Ref<Request>;
enum class Finish { stop, tool_calls, length, content_filter, error, stub, fallback, compact_required };
using CounterValue = std::variant<std::int64_t, std::uint64_t, double>;
struct Counter {
  std::string name;
  CounterValue value;
};
struct Usage {
  std::int64_t input_tokens = 0, uncached_input_tokens = 0, cached_input_tokens = 0, cache_write_input_tokens = 0, output_tokens = 0, reasoning_tokens = 0;
  bool reasoning_tokens_reported = false;
  double cost = 0;
  bool reported = false;
  std::string usage_anomaly;
  std::vector<std::string> reported_fields;
  std::vector<Counter> raw_counters;
  std::optional<std::int64_t> raw_input_tokens;
  std::string input_accounting = "unknown";
  bool final = false;
};
struct Response {
  Message message;
  Finish finish_reason = Finish::error;
  Usage usage;
  std::uint64_t provider_response_count = 1;
  std::string provider_generation_id, returned_model, actual_provider, service_tier;
  std::vector<std::string> attempt_ids;
  std::string reasoning_context;
};

// Core-owned control blocks/deleters are essential across dlclose: a returned
// response may remain in history after its converter image has unloaded.
class NativeValues final {
public:
  [[nodiscard]] static Result<ToolBatch> seal_provider_tools(std::vector<std::string>);
  [[nodiscard]] static Result<MessageBatch> seal_messages(std::vector<Message>);
  [[nodiscard]] static Result<FrozenInput> seal_input(std::vector<MessageSlice>);
  [[nodiscard]] static Result<FrozenLeftRef> seal_left(LeftStamp, MessageBatch, FrozenLeftRef parent = {});
  [[nodiscard]] static Result<RequestRef> seal_request(Request);
  [[nodiscard]] static Result<ResponseRef> seal_response(Response);
  [[nodiscard]] static Result<AssistantDeltaRef> seal_assistant_delta(AssistantDelta);
  [[nodiscard]] static Result<AssistantPreviewRef> append_assistant_preview(AssistantPreviewRef, AssistantDeltaRef);
};

// Canonical native boundary (not a replacement for the permissive legacy
// journal importer). Move open values out of the temporary JSON DOM. Reject
// duplicate keys and integers outside JSON's exact 64-bit native range.
[[nodiscard]] Result<Json> parse_json(std::string_view);
[[nodiscard]] Result<ToolResult> decode_tool_result(Json);
[[nodiscard]] Result<SnapshotRef> decode_snapshot_reference(Json);
[[nodiscard]] Result<Message> decode_message(Json);
[[nodiscard]] Result<Json> encode_message(Message const&);
[[nodiscard]] Result<MessageBatch> decode_messages(Json, std::size_t reserve_hint = 0);
[[nodiscard]] Result<Json> encode_messages(MessageBatch const&);
[[nodiscard]] Result<RequestRef> decode_request(Json, std::size_t reserve_hint = 0);
// The JSON envelope carries only externally authored suffix messages.
// A sealed owner batch is consumed directly, never serialized through it.
[[nodiscard]] Result<RequestRef> decode_request_with_prefix(Json, MessageBatch, std::size_t reserve_hint = 0);
[[nodiscard]] Result<RequestRef> decode_request_with_tools(Json, MessageBatch, ToolBatch, std::size_t reserve_hint = 0);
[[nodiscard]] Result<RequestRef> decode_request_with_input(Json, MessageBatch, ToolBatch, FrozenInput, std::size_t reserve_hint = 0);
[[nodiscard]] Result<Json> encode_request(Request const&);
[[nodiscard]] Result<ResponseRef> decode_response(Json);
[[nodiscard]] Result<Json> encode_response(Response const&);
// Detached semantic/scalar receipt. It is intentionally a distinct type
// from the complete durable response encoding.
struct ReplayLocator {
  ShapeId shape;
  std::string endpoint_id, model_id;
  bool has_source;
};
struct ResponseFacts {
  Json semantic;
  ReplayLocator replay;
};
[[nodiscard]] Result<ResponseFacts> encode_response_facts(ResponseRef);
struct ToolCallLocator {
  std::string call_id;
  std::size_t part_index;
};
struct TerminalPartsFacts {
  std::size_t count = 0;
  std::string text, reasoning;
  std::vector<ToolCallLocator> calls;
};
struct TerminalFacts {
  Json semantic;
  ReplayLocator replay;
  TerminalPartsFacts parts;
};
[[nodiscard]] Result<TerminalFacts> encode_terminal_facts(ResponseRef);

struct TerminalPartsIndex {
  std::size_t count = 0, answer_bytes = 0, reasoning_bytes = 0;
  std::vector<ToolCallLocator> calls;
};
struct TerminalIndex {
  Json semantic;
  ReplayLocator replay;
  TerminalPartsIndex parts;
};
struct ClassifiedTerminalIndex {
  TerminalIndex index;
  bool has_nonblank_answer;
};
[[nodiscard]] Result<ClassifiedTerminalIndex> encode_classified_terminal_index(ResponseRef);
[[nodiscard]] Result<TerminalIndex> encode_terminal_index(ResponseRef);
// The consumer reads synchronously while the response (or joined buffer) is pinned.
template <class Member, class Consume>
  requires(std::is_same_v<Member, Text> || std::is_same_v<Member, Reasoning>)
[[nodiscard]] auto read_terminal_text(ResponseRef response, std::size_t expected, Consume consume) -> Result<std::invoke_result_t<Consume, std::string_view>> {
  if(!response) return Error{ErrorKind::schema, "missing terminal response pin"};
  std::string_view single = "";
  std::size_t extent = 0;
  for(auto const& part : response->message.parts) {
    auto* member = std::get_if<Member>(&part);
    if(!member || member->text.empty()) continue;
    if(member->text.size() > expected - extent) return Error{ErrorKind::schema, "terminal text extent changed"};
    extent += member->text.size();
    single = member->text;
  }
  if(extent != expected) return Error{ErrorKind::schema, "terminal text extent changed"};
  if(single.size() == extent) return consume(single);
  auto bytes = std::unique_ptr<char[]>(new(std::nothrow) char[extent]);
  if(!bytes) return Error{ErrorKind::limit, "terminal text allocation failed"};
  std::size_t position = 0;
  for(auto const& part : response->message.parts) {
    if(auto* member = std::get_if<Member>(&part)) {
      std::memcpy(bytes.get() + position, member->text.data(), member->text.size());
      position += member->text.size();
    }
  }
  return consume(std::string_view(bytes.get(), extent));
}
[[nodiscard]] std::optional<std::string_view> finish_name(Finish) noexcept;

template <class Consume>
[[nodiscard]] auto present_terminal_text(ResponseRef response, std::size_t bytes, bool terminal, Consume consume)
    -> Result<std::invoke_result_t<Consume, std::string_view, std::string_view>> {
  if(!response || !response->message.replay || response->message.role != Role::assistant || response->message.state != State::complete)
    return Error{ErrorKind::schema, "invalid accepted response pin"};
  auto reason = finish_name(response->finish_reason);
  if(!reason) return Error{ErrorKind::schema, "invalid accepted finish reason"};
  return read_terminal_text<Text>(std::move(response), bytes, [&](std::string_view text) {
    if(terminal && text.empty()) return consume("The LLM completed this turn without producing a final answer.", "fallback");
    return consume(text, terminal ? *reason : std::string_view("tool_calls"));
  });
}
enum class ReplayMember { canonical, source };
[[nodiscard]] Result<bool> response_replay_contains(ResponseRef, ReplayMember, std::string_view key);
[[nodiscard]] Result<Json> read_response_parts(ResponseRef);
// Consume only the addressed call while the sealed owner is held for this synchronous read.
template <class Consume>
[[nodiscard]] auto visit_response_tool_call(ResponseRef response, std::size_t index, std::string_view call_id, Consume consume)
    -> Result<std::invoke_result_t<Consume, ToolCall const&>> {
  if(!response || index >= response->message.parts.size()) return Error{ErrorKind::schema, "invalid native tool part locator"};
  auto const* call = std::get_if<ToolCall>(&response->message.parts[index]);
  if(!call || call->call_id != call_id) return Error{ErrorKind::schema, "native tool part identity changed"};
  return consume(*call);
}
[[nodiscard]] Result<Json> read_response_tool_call(ResponseRef, std::size_t part_index, std::string call_id);

[[nodiscard]] Result<Json> encode_assistant_preview_parts(AssistantPreviewRef);
} // namespace pal::native_v1::ir
