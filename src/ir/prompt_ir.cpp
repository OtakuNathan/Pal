#if defined(PAL_NATIVE_REQUIRE_IR_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native IR must compile with exceptions disabled"
#endif
#include "pal_native/prompt_ir.hpp"
#include "pal_native/legacy_request_record.hpp"
#include "pal_native/wire_diagnostics.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "pal_native/json_tokens.hpp"
#include "pal_native/json_values.hpp"
#include <map>
#include <set>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace pal::native_v1::ir {
namespace {
// Explicit propagation: one success or one typed error. No hidden
// defaults and no exception-based exit. Helpers are local to this TU.
#define IR_REQUIRE(condition, message)                                                             \
    do {                                                                                           \
        if (!(condition))                                                                          \
            return Error{ErrorKind::schema, message};                                              \
    } while (false)
#define IR_STATUS(expression)                                                                      \
    do {                                                                                           \
        if (auto error = (expression))                                                             \
            return *error;                                                                         \
    } while (false)
#define IR_TRY(name, expression)                                                                   \
    auto name##_result = (expression);                                                             \
    if (auto* error = std::get_if<Error>(&name##_result))                                          \
        return *error;                                                                             \
    auto name = std::get<0>(std::move(name##_result))
#define IR_ASSIGN(target, expression)                                                              \
    do {                                                                                           \
        auto result = (expression);                                                                \
        if (auto* error = std::get_if<Error>(&result))                                             \
            return *error;                                                                         \
        (target) = std::get<0>(std::move(result));                                                 \
    } while (false)

// The SAX parser owns parser progress. The sink retains order and refuses
// bounds/duplicate fields with the SAX boolean contract. No throw on input.
// The common IR library owns exactly one scalar lexer instantiation. The
// shape compiler and ordinary DOM builder consume the same token contract.
struct ScalarLexer final : nlohmann::json_sax<Json> {
    lease::access::exclusive_access<JsonTokenSink> sink;
    explicit ScalarLexer(lease::access::exclusive_access<JsonTokenSink> consumer)
        : sink(std::move(consumer)) {}
    bool null() override {
        return sink->null();
    }
    bool boolean(bool value) override {
        return sink->boolean(value);
    }
    bool number_integer(number_integer_t value) override {
        return sink->number_integer(value);
    }
    bool number_unsigned(number_unsigned_t value) override {
        return sink->number_unsigned(value);
    }
    bool number_float(number_float_t value, string_t const& lexical) override {
        return sink->number_float(value, lexical);
    }
    bool string(string_t& value) override {
        return sink->string(value);
    }
    bool binary(binary_t&) override {
        return false;
    }
    bool start_object(std::size_t size) override {
        return sink->start_object(size);
    }
    bool key(string_t& value) override {
        return sink->key(value);
    }
    bool end_object() override {
        return sink->end_object();
    }
    bool start_array(std::size_t size) override {
        return sink->start_array(size);
    }
    bool end_array() override {
        return sink->end_array();
    }
    Status error() const noexcept {
        return sink.borrow_ro().read([](auto const& value) { return value.error(); });
    }
    bool parse_error(std::size_t, std::string const&, nlohmann::detail::exception const&) override {
        return false;
    }
};
struct Builder final : JsonTokenSink {
    Json root;
    struct Frame {
        Json* value;
        std::optional<std::string> key;
    };
    std::vector<Frame> stack;
    std::size_t nodes = 0, depth_offset = 0;
    bool have_root = false;
    Status failure;
    bool reject(ErrorKind kind, std::string_view message) {
        failure = Error{kind, message};
        return false;
    }
    Json* add(Json value) {
        if (++nodes > 2'000'000) {
            reject(ErrorKind::limit, "IR JSON node limit");
            return nullptr;
        }
        if (stack.empty()) {
            if (have_root) {
                reject(ErrorKind::syntax, "duplicate JSON root");
                return nullptr;
            }
            have_root = true;
            root = std::move(value);
            return &root;
        }
        auto& frame = stack.back();
        if (frame.value->is_array()) {
            frame.value->push_back(std::move(value));
            return &frame.value->back();
        }
        if (!frame.key || frame.value->contains(*frame.key)) {
            reject(ErrorKind::schema, "duplicate or missing JSON key");
            return nullptr;
        }
        auto key = std::move(*frame.key);
        frame.key.reset();
        return &((*frame.value)[key] = std::move(value));
    }
    bool null() override {
        return add(nullptr) != nullptr;
    }
    bool boolean(bool value) override {
        return add(value) != nullptr;
    }
    bool number_integer(number_integer_t value) override {
        return add(value) != nullptr;
    }
    bool number_unsigned(number_unsigned_t value) override {
        return add(value) != nullptr;
    }
    bool number_float(number_float_t value, string_t const& token) override {
        if (!std::isfinite(value) || token.find_first_of(".eE") == token.npos)
            return reject(ErrorKind::schema, "JSON number outside native range");
        return add(value) != nullptr;
    }
    bool string(string_t& value) override {
        return add(std::move(value)) != nullptr;
    }
    bool push(Json value) {
        if (stack.size() >= 128 - depth_offset)
            return reject(ErrorKind::limit, "IR JSON depth limit");
        auto* child = add(std::move(value));
        if (!child)
            return false;
        stack.push_back({child, {}});
        return true;
    }
    bool start_object(std::size_t) override {
        return push(Json::object());
    }
    bool key(string_t& value) override {
        stack.back().key = std::move(value);
        return true;
    }
    bool end_object() override {
        stack.pop_back();
        return true;
    }
    bool start_array(std::size_t) override {
        return push(Json::array());
    }
    bool end_array() override {
        stack.pop_back();
        return true;
    }
    Status error() const noexcept override {
        return failure;
    }
};
#define ENUM_TABLE(Type, ...)                                                                      \
    constexpr auto Type##_names = std::to_array<std::pair<Type, std::string_view>>({__VA_ARGS__})
ENUM_TABLE(Role, {Role::system, "system"}, {Role::developer, "developer"}, {Role::user, "user"},
           {Role::assistant, "assistant"}, {Role::tool, "tool"});
ENUM_TABLE(State, {State::in_progress, "in_progress"}, {State::complete, "complete"},
           {State::incomplete, "incomplete"});
ENUM_TABLE(Scope, {Scope::persistent, "persistent"},
           {Scope::next_user_message, "next_user_message"});
ENUM_TABLE(Region, {Region::unspecified, "unspecified"}, {Region::stable_system, "stable_system"},
           {Region::settled_history, "settled_history"}, {Region::active_input, "active_input"},
           {Region::active_history, "active_history"}, {Region::active_dynamic, "active_dynamic"});
ENUM_TABLE(Effect, {Effect::none, "none"}, {Effect::not_started, "not_started"},
           {Effect::not_applied, "not_applied"}, {Effect::applied, "applied"},
           {Effect::unknown, "unknown"});
ENUM_TABLE(Thinking, {Thinking::off, "off"}, {Thinking::minimal, "minimal"}, {Thinking::low, "low"},
           {Thinking::medium, "medium"}, {Thinking::high, "high"}, {Thinking::xhigh, "xhigh"},
           {Thinking::max, "max"});
ENUM_TABLE(ThinkingSelection, {ThinkingSelection::configured, "configured"},
           {ThinkingSelection::lowest_supported, "lowest_supported"});
ENUM_TABLE(ReasoningContext, {ReasoningContext::automatic, "auto"},
           {ReasoningContext::current_turn, "current_turn"},
           {ReasoningContext::all_turns, "all_turns"});
ENUM_TABLE(Finish, {Finish::stop, "stop"}, {Finish::tool_calls, "tool_calls"},
           {Finish::length, "length"}, {Finish::content_filter, "content_filter"},
           {Finish::error, "error"}, {Finish::stub, "stub"}, {Finish::fallback, "fallback"},
           {Finish::compact_required, "compact_required"});
#undef ENUM_TABLE
Status object(Json const& j) {
    IR_REQUIRE(j.is_object(), "expected IR object");
    return {};
}
Status array(Json const& j) {
    IR_REQUIRE(j.is_array(), "expected IR array");
    return {};
}
Status fields(Json const& j, std::initializer_list<std::string_view> required,
              std::initializer_list<std::string_view> optional = {}) {
    IR_STATUS(object(j));
    for (auto const& key : required)
        IR_REQUIRE(j.contains(key), "missing IR field");
    for (auto it = j.begin(); it != j.end(); ++it)
        IR_REQUIRE(std::find(required.begin(), required.end(), it.key()) != required.end() ||
                       std::find(optional.begin(), optional.end(), it.key()) != optional.end(),
                   "unknown IR field");
    return {};
}
// Only used after fields() has established this required key.
Json& field(Json& j, char const* key) {
    return *j.find(key);
}
Result<std::string> text(Json& v) {
    IR_REQUIRE(v.is_string(), "expected IR string");
    return std::move(v.get_ref<std::string&>());
}
Result<std::string> text(Json& j, char const* k) {
    return text(field(j, k));
}
Status identifier(std::string_view value) {
    IR_REQUIRE(value.find_first_not_of(" \t\r\n\v\f") != value.npos, "empty IR identity");
    return {};
}
Result<std::string> id(Json& j, char const* k) {
    IR_TRY(v, text(j, k));
    IR_STATUS(identifier(v));
    return v;
}
Result<std::optional<std::string>> optional_text(Json& j, char const* k) {
    auto& v = field(j, k);
    if (v.is_null())
        return std::optional<std::string>{};
    IR_TRY(value, text(v));
    return std::optional<std::string>(std::move(value));
}
Result<Json> take_object(Json& j, char const* k) {
    auto& v = field(j, k);
    IR_STATUS(object(v));
    return std::move(v);
}
Result<std::optional<Json>> optional_object(Json& j, char const* k) {
    auto& v = field(j, k);
    if (v.is_null())
        return std::optional<Json>{};
    IR_STATUS(object(v));
    return std::optional<Json>(std::move(v));
}
Result<bool> boolean(Json& j, char const* k) {
    auto& v = field(j, k);
    IR_REQUIRE(v.is_boolean(), "expected IR boolean");
    return v.get<bool>();
}
Result<std::uint64_t> natural(Json& v) {
    if (v.is_number_unsigned())
        return v.get<std::uint64_t>();
    IR_REQUIRE(v.is_number_integer(), "expected IR integer");
    auto n = v.get<std::int64_t>();
    IR_REQUIRE(n >= 0, "negative IR integer");
    return static_cast<std::uint64_t>(n);
}
Result<std::uint64_t> natural(Json& j, char const* k, bool positive = false) {
    IR_TRY(n, natural(field(j, k)));
    IR_REQUIRE(!positive || n, "nonpositive IR bound");
    return n;
}
Result<std::vector<std::string>> texts(Json& j, char const* k) {
    auto& v = field(j, k);
    IR_STATUS(array(v));
    std::vector<std::string> out;
    out.reserve(v.size());
    for (auto& item : v) {
        IR_TRY(value, text(item));
        out.push_back(std::move(value));
    }
    return out;
}
template <class E, std::size_t N>
Result<E> parse_enum(Json& v, std::array<std::pair<E, std::string_view>, N> const& names) {
    IR_REQUIRE(v.is_string(), "expected IR enum");
    auto const& s = v.get_ref<std::string const&>();
    for (auto [e, name] : names)
        if (s == name)
            return e;
    return Error{ErrorKind::schema, "unknown IR enum value"};
}
template <class E, std::size_t N>
std::optional<std::string_view> name(E value,
                                     std::array<std::pair<E, std::string_view>, N> const& names) {
    for (auto [e, s] : names)
        if (value == e)
            return s;
    return {};
}
template <class E, std::size_t N>
Status valid_enum(E value, std::array<std::pair<E, std::string_view>, N> const& names) {
    IR_REQUIRE(name(value, names).has_value(), "invalid IR enum value");
    return {};
}
template <class T> Json nullable(std::optional<T> const& v) {
    return v ? Json(*v) : Json(nullptr);
}
Result<SnapshotRef> snapshot(Json v) {
    IR_STATUS(
        fields(v, {"snapshot_id", "path", "digest", "size_bytes", "origin_call_id", "coverage"}));
    IR_TRY(snapshot_id, id(v, "snapshot_id"));
    IR_TRY(path, text(v, "path"));
    IR_TRY(digest, text(v, "digest"));
    IR_TRY(size, natural(v, "size_bytes"));
    IR_TRY(origin, text(v, "origin_call_id"));
    IR_TRY(coverage, text(v, "coverage"));
    return SnapshotRef{std::move(snapshot_id), std::move(path),    std::move(digest), size,
                       std::move(origin),      std::move(coverage)};
}
Json encode_snapshot(SnapshotRef const& v) {
    return {{"snapshot_id", v.snapshot_id},
            {"path", v.path},
            {"digest", v.digest},
            {"size_bytes", v.size_bytes},
            {"origin_call_id", v.origin_call_id},
            {"coverage", v.coverage}};
}
Result<Part> decode_part(Json v) {
    IR_STATUS(object(v));
    auto it = v.find("kind");
    IR_REQUIRE(it != v.end() && it->is_string(), "expected IR part kind");
    auto kind = it->get<std::string>();
    if (kind == "text") {
        IR_STATUS(fields(v, {"kind", "text"}));
        IR_TRY(value, text(v, "text"));
        return Part{Text{std::move(value)}};
    }
    if (kind == "image") {
        IR_STATUS(fields(v, {"kind", "source", "media_type"}));
        IR_TRY(source, text(v, "source"));
        IR_TRY(media, optional_text(v, "media_type"));
        return Part{Image{std::move(source), std::move(media)}};
    }
    if (kind == "artifact_ref") {
        IR_STATUS(fields(v, {"kind", "artifact_id", "artifact_kind", "file_name", "summary",
                             "status", "available_actions"}));
        ArtifactRef r;
        IR_ASSIGN(r.artifact_id, id(v, "artifact_id"));
        IR_ASSIGN(r.kind, text(v, "artifact_kind"));
        IR_ASSIGN(r.file_name, text(v, "file_name"));
        IR_ASSIGN(r.summary, text(v, "summary"));
        IR_ASSIGN(r.status, text(v, "status"));
        IR_ASSIGN(r.available_actions, texts(v, "available_actions"));
        return Part{std::move(r)};
    }
    if (kind == "reasoning") {
        IR_STATUS(fields(v, {"kind", "text", "redacted"}));
        IR_TRY(value, text(v, "text"));
        IR_TRY(redacted, boolean(v, "redacted"));
        return Part{Reasoning{std::move(value), redacted}};
    }
    if (kind == "tool_call") {
        IR_STATUS(fields(v, {"kind", "call_id", "name", "arguments"}));
        ToolCall r;
        IR_ASSIGN(r.call_id, id(v, "call_id"));
        IR_ASSIGN(r.name, id(v, "name"));
        IR_ASSIGN(r.arguments, take_object(v, "arguments"));
        return Part{std::move(r)};
    }
    if (kind == "tool_result") {
        IR_STATUS(fields(v,
                         {"kind", "call_id", "name", "content", "ok", "status", "structured",
                          "context_delivery", "replay_result_ref", "snapshot_refs"},
                         {"effect"}));
        ToolResult r;
        IR_ASSIGN(r.call_id, id(v, "call_id"));
        IR_ASSIGN(r.name, id(v, "name"));
        IR_ASSIGN(r.content, text(v, "content"));
        IR_ASSIGN(r.ok, boolean(v, "ok"));
        IR_ASSIGN(r.status, text(v, "status"));
        IR_ASSIGN(r.structured, optional_object(v, "structured"));
        IR_ASSIGN(r.context_delivery, optional_object(v, "context_delivery"));
        IR_ASSIGN(r.replay_result_ref, text(v, "replay_result_ref"));
        auto& refs = field(v, "snapshot_refs");
        IR_STATUS(array(refs));
        r.snapshot_refs.reserve(refs.size());
        for (auto& ref : refs) {
            IR_TRY(value, snapshot(std::move(ref)));
            r.snapshot_refs.push_back(std::move(value));
        }
        if (auto effect = v.find("effect"); effect != v.end() && !effect->is_null())
            IR_ASSIGN(r.effect, parse_enum(*effect, Effect_names));
        return Part{std::move(r)};
    }
    return Error{ErrorKind::schema, "unknown IR part kind"};
}
Json encode_tool_call(ToolCall const& call) {
    return {{"kind", "tool_call"},
            {"call_id", call.call_id},
            {"name", call.name},
            {"arguments", call.arguments}};
}
Json encode_part(Part const& p) {
    return std::visit(
        [](auto const& v) -> Json {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, Text>)
                return {{"kind", "text"}, {"text", v.text}};
            else if constexpr (std::is_same_v<T, Image>)
                return {{"kind", "image"},
                        {"source", v.source},
                        {"media_type", nullable(v.media_type)}};
            else if constexpr (std::is_same_v<T, ArtifactRef>)
                return {{"kind", "artifact_ref"},
                        {"artifact_id", v.artifact_id},
                        {"artifact_kind", v.kind},
                        {"file_name", v.file_name},
                        {"summary", v.summary},
                        {"status", v.status},
                        {"available_actions", v.available_actions}};
            else if constexpr (std::is_same_v<T, Reasoning>)
                return {{"kind", "reasoning"}, {"text", v.text}, {"redacted", v.redacted}};
            else if constexpr (std::is_same_v<T, ToolCall>)
                return encode_tool_call(v);
            else {
                Json refs = Json::array();
                for (auto const& x : v.snapshot_refs)
                    refs.push_back(encode_snapshot(x));
                Json out = {{"kind", "tool_result"},
                            {"call_id", v.call_id},
                            {"name", v.name},
                            {"content", v.content},
                            {"ok", v.ok},
                            {"status", v.status},
                            {"structured", nullable(v.structured)},
                            {"context_delivery", nullable(v.context_delivery)},
                            {"replay_result_ref", v.replay_result_ref},
                            {"snapshot_refs", std::move(refs)}};
                if (v.effect)
                    out["effect"] = *name(*v.effect, Effect_names);
                return out;
            }
        },
        p);
}
Status validate_message(MessageView m) {
    IR_STATUS(identifier(m.message_id));
    IR_REQUIRE(m.metadata.is_object(), "expected IR object");
    IR_REQUIRE(m.valid_model_controls(), "invalid typed model controls");
    IR_STATUS(valid_enum(m.role, Role_names));
    IR_STATUS(valid_enum(m.state, State_names));
    IR_STATUS(valid_enum(m.instruction_scope, Scope_names));
    IR_STATUS(valid_enum(m.prompt_region, Region_names));
    IR_REQUIRE(!m.replay || m.role == Role::assistant, "replay requires assistant role");
    if (m.replay) {
        IR_STATUS(m.read_replay([](Replay const& replay) -> Status {
            IR_STATUS(identifier(replay.shape.value));
            IR_STATUS(identifier(replay.endpoint_id));
            IR_STATUS(identifier(replay.model_id));
            IR_STATUS(object(replay.payload));
            if (replay.source_payload)
                IR_STATUS(object(*replay.source_payload));
            return {};
        }));
    }
    if (m.instruction_scope == Scope::next_user_message)
        IR_REQUIRE((m.role == Role::system || m.role == Role::developer) && !m.parts.empty() &&
                       std::all_of(m.parts.begin(), m.parts.end(),
                                   [](auto const& p) { return std::holds_alternative<Text>(p); }),
                   "invalid turn-scoped instruction");
    for (auto const& p : m.parts) {
        IR_REQUIRE(!p.valueless_by_exception(), "invalid IR part");
        if (std::holds_alternative<Reasoning>(p) || std::holds_alternative<ToolCall>(p))
            IR_REQUIRE(m.role == Role::assistant, "assistant part on wrong role");
        else if (std::holds_alternative<ToolResult>(p))
            IR_REQUIRE(m.role == Role::tool, "tool result on wrong role");
        else if (std::holds_alternative<ArtifactRef>(p))
            IR_REQUIRE(m.role == Role::user, "artifact on wrong role");
        auto status = std::visit(
            [](auto const& v) -> Status {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, ArtifactRef>)
                    IR_STATUS(identifier(v.artifact_id));
                else if constexpr (std::is_same_v<T, ToolCall>) {
                    IR_STATUS(identifier(v.call_id));
                    IR_STATUS(identifier(v.name));
                    IR_STATUS(object(v.arguments));
                } else if constexpr (std::is_same_v<T, ToolResult>) {
                    IR_STATUS(identifier(v.call_id));
                    IR_STATUS(identifier(v.name));
                    if (v.structured)
                        IR_STATUS(object(*v.structured));
                    if (v.context_delivery)
                        IR_STATUS(object(*v.context_delivery));
                    if (v.effect)
                        IR_STATUS(valid_enum(*v.effect, Effect_names));
                    for (auto const& ref : v.snapshot_refs)
                        IR_STATUS(identifier(ref.snapshot_id));
                }
                return {};
            },
            p);
        IR_STATUS(status);
    }
    return {};
}
std::optional<EffortUpdate> parse_effort_record(Json const& raw);
std::optional<EffortBindingIdentity> legacy_effort_binding(Json const& raw);
Status validate_message_record(MessageView m) {
    IR_REQUIRE(m.valid_owner_context(), "invalid owner context record");
    IR_REQUIRE(m.valid_owner_replay_controls(), "invalid owner replay control record");
    IR_REQUIRE(m.valid_owner_commitments(), "invalid owner commitment record");
    IR_REQUIRE(m.valid_owner_diagnostics(), "invalid provider diagnostic record");
    IR_REQUIRE(m.valid_owner_summary(), "invalid owner text summary record");
    IR_REQUIRE(m.valid_owner_prompt_provenance(), "invalid owner prompt provenance record");
    IR_REQUIRE(m.valid_legacy_effort_spelling([](EffortEvent const& event, Json const& raw) {
        auto decoded = parse_effort_record(raw);
        if (auto* typed = std::get_if<EffortUpdate>(&event))
            return decoded && *decoded == *typed;
        auto* malformed = std::get_if<MalformedEffortUpdate>(&event);
        return malformed && !decoded && malformed->historical_binding == legacy_effort_binding(raw);
    }),
               "legacy effort spelling differs from its semantic event");
    IR_REQUIRE(m.valid_legacy_continuity_spelling(),
               "legacy continuity spelling differs from its cache boundary");
    return validate_message(std::move(m));
}
Status decode_temperature(Json& v, Policy& p) {
    auto& temp = field(v, "temperature");
    if (!temp.is_null()) {
        IR_REQUIRE(temp.is_number(), "invalid temperature");
        p.temperature = temp.get<double>();
        IR_REQUIRE(std::isfinite(*p.temperature), "nonfinite temperature");
    }
    return {};
}
Result<Policy> decode_policy(Json v, std::optional<ResolvedPolicy> resolved = {}) {
    Policy p;
    if (resolved) {
        IR_STATUS(fields(v, {"temperature", "tool_choice"}));
        p.max_output_tokens = resolved->max_output_tokens;
        p.thinking_level = resolved->thinking_level;
        p.thinking_budget_tokens = resolved->thinking_budget_tokens;
        p.thinking_selection = resolved->thinking_selection;
        p.reasoning_context = resolved->reasoning_context;
        IR_STATUS(decode_temperature(v, p));
        IR_ASSIGN(p.tool_choice, text(v, "tool_choice"));
        return p;
    }
    IR_STATUS(
        fields(v, {"max_output_tokens", "temperature", "thinking_level", "thinking_budget_tokens",
                   "tool_choice", "thinking_selection", "reasoning_context"}));
    IR_ASSIGN(p.max_output_tokens, natural(v, "max_output_tokens", true));
    IR_STATUS(decode_temperature(v, p));
    auto& thinking = field(v, "thinking_level");
    if (!thinking.is_null())
        IR_ASSIGN(p.thinking_level, parse_enum(thinking, Thinking_names));
    auto& budget = field(v, "thinking_budget_tokens");
    if (!budget.is_null()) {
        IR_TRY(n, natural(budget));
        IR_REQUIRE(n > 0, "invalid thinking budget");
        p.thinking_budget_tokens = n;
    }
    IR_ASSIGN(p.tool_choice, text(v, "tool_choice"));
    IR_ASSIGN(p.thinking_selection,
              parse_enum(field(v, "thinking_selection"), ThinkingSelection_names));
    auto& reasoning = field(v, "reasoning_context");
    if (!reasoning.is_null())
        IR_ASSIGN(p.reasoning_context, parse_enum(reasoning, ReasoningContext_names));
    return p;
}
Status validate_policy(Policy const& p) {
    IR_REQUIRE(p.max_output_tokens > 0, "nonpositive output bound");
    IR_REQUIRE(!p.temperature || std::isfinite(*p.temperature), "nonfinite temperature");
    IR_REQUIRE(!p.thinking_budget_tokens || *p.thinking_budget_tokens > 0,
               "nonpositive thinking bound");
    if (p.thinking_level)
        IR_STATUS(valid_enum(*p.thinking_level, Thinking_names));
    IR_STATUS(valid_enum(p.thinking_selection, ThinkingSelection_names));
    if (p.reasoning_context)
        IR_STATUS(valid_enum(*p.reasoning_context, ReasoningContext_names));
    return {};
}
Json encode_policy(Policy const& p) {
    return {{"max_output_tokens", p.max_output_tokens},
            {"temperature", nullable(p.temperature)},
            {"thinking_level",
             p.thinking_level ? Json(*name(*p.thinking_level, Thinking_names)) : Json(nullptr)},
            {"thinking_budget_tokens", nullable(p.thinking_budget_tokens)},
            {"tool_choice", p.tool_choice},
            {"thinking_selection", *name(p.thinking_selection, ThinkingSelection_names)},
            {"reasoning_context", p.reasoning_context
                                      ? Json(*name(*p.reasoning_context, ReasoningContext_names))
                                      : Json(nullptr)}};
}
} // namespace
Status scan_json(std::string_view input, JsonTokenSink& sink) {
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    // The scalar text lexer treats raw NUL as end of input. Refuse a truncated
    // prefix before scanning, including for schema-specific consumers.
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    ScalarLexer lexer(lease::access::make_rw(sink));
    if (!Json::sax_parse(input.begin(), input.end(), &lexer))
        return lexer.error().value_or(Error{ErrorKind::syntax, "invalid canonical IR JSON"});
    return lexer.error();
}

Result<Json> parse_json(std::string_view input, JsonScanMode mode) {
    Builder builder;
    if (auto error = scan_json(input, builder, mode))
        return *error;
    if (!builder.have_root || !builder.stack.empty())
        return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
    return std::move(builder.root);
}
Result<Json> parse_json(std::string_view input) {
    return parse_json(input, JsonScanMode::automatic);
}
Result<SnapshotRef> decode_snapshot_reference(Json v) {
    if (!v.is_object())
        return Error{ErrorKind::schema, "snapshot reference object required"};
    if (!v.contains("origin_call_id"))
        v["origin_call_id"] = "";
    if (!v.contains("coverage"))
        v["coverage"] = "unknown";
    return snapshot(std::move(v));
}
Result<ToolResult> decode_tool_result(Json v) {
    auto result = decode_part(std::move(v));
    if (auto* error = std::get_if<Error>(&result))
        return *error;
    auto* tool = std::get_if<ToolResult>(&std::get<Part>(result));
    if (!tool)
        return Error{ErrorKind::schema, "tool result part required"};
    return std::move(*tool);
}
// The old public envelope has a 128 MiB ASCII JSON limit, 2M nodes and
// depth 128. Keep those admission bounds for the typed input without writing
// an envelope merely to measure it. Count the exact Python canonical spelling
// of scalar strings; open objects already arrived in that spelling.
Result<ToolResult> decode_authored_tool_result(AuthoredToolResult input) {
    auto& result = input.value;
    IR_REQUIRE(!result.structured && !result.context_delivery,
               "authored object must use its open field");
    IR_STATUS(identifier(result.call_id));
    IR_STATUS(identifier(result.name));
    IR_REQUIRE(!result.status.empty(), "empty authored tool result status");
    constexpr std::size_t byte_limit = 128 * 1024 * 1024, node_limit = 2'000'000;
    constexpr std::string_view shell =
        R"json({"kind":"tool_result","call_id":"","name":"","content":"","ok":true,"status":"","structured":null,"context_delivery":null,"replay_result_ref":"","snapshot_refs":[]})json";
    constexpr std::string_view ref_shell =
        R"json({"snapshot_id":"","path":"","digest":"","size_bytes":0,"origin_call_id":"","coverage":""})json";
    std::size_t bytes = shell.size() + !result.ok -
                        4 * (bool(input.structured_json) + bool(input.context_delivery_json));
    // Root plus ten children; the two open values replace their null nodes.
    std::size_t nodes =
        11 + bool(result.effect) - bool(input.structured_json) - bool(input.context_delivery_json);
    auto debit = [&](std::size_t count) -> Status {
        if (count > byte_limit - bytes)
            return Error{ErrorKind::limit, "IR JSON byte limit"};
        bytes += count;
        return {};
    };
    // For ordinary tool results the conservative bound proves admission
    // without scanning the scalar output again just to count JSON escapes.
    // The exact (allocation-free) calculation is only needed near the limit.
    std::size_t extra_upper = 0;
    auto scalar = [&](std::string_view value) -> Status {
        IR_STATUS(debit(value.size()));
        if (!valid_utf8(value))
            return Error{ErrorKind::schema, "invalid authored tool result UTF-8"};
        extra_upper += std::min(byte_limit - extra_upper, value.size() * 5);
        return {};
    };
    const std::array<std::string_view, 5> fields{result.call_id, result.name, result.content,
                                                 result.status, result.replay_result_ref};
    for (auto field : fields)
        IR_STATUS(scalar(field));
    if (result.effect) {
        auto spelling = name(*result.effect, Effect_names);
        IR_REQUIRE(spelling, "invalid IR enum value");
        IR_STATUS(debit(std::string_view(R"json(,"effect":"")json").size() + spelling->size()));
    }
    if (result.snapshot_refs.size() > (node_limit - nodes) / 7)
        return Error{ErrorKind::limit, "IR JSON node limit"};
    nodes += result.snapshot_refs.size() * 7;
    bool first = true;
    for (auto const& ref : result.snapshot_refs) {
        IR_STATUS(identifier(ref.snapshot_id));
        IR_STATUS(debit(ref_shell.size() + !first));
        first = false;
        for (auto n = ref.size_bytes; n >= 10; n /= 10)
            IR_STATUS(debit(1));
        IR_STATUS(scalar(ref.snapshot_id));
        IR_STATUS(scalar(ref.path));
        IR_STATUS(scalar(ref.digest));
        IR_STATUS(scalar(ref.origin_call_id));
        IR_STATUS(scalar(ref.coverage));
    }
    if (input.structured_json)
        IR_STATUS(debit(input.structured_json->size()));
    if (input.context_delivery_json)
        IR_STATUS(debit(input.context_delivery_json->size()));
    if (extra_upper > byte_limit - bytes) {
        auto measure_extra = [&](std::string_view value) -> Status {
            std::size_t escaped = 0;
            // Valid UTF-8: a continuation byte contributes nothing beyond its lead.
            for (unsigned char c : value) {
                if (c < 0x80) {
                    if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' ||
                        c == '\t')
                        escaped += 2;
                    else
                        escaped += c < 0x20 || c == 0x7f ? 6 : 1;
                } else if (c >= 0xc0)
                    escaped += c >= 0xf0 ? 12 : 6;
            }
            return debit(escaped - value.size());
        };
        for (auto field : fields)
            IR_STATUS(measure_extra(field));
        for (auto const& ref : result.snapshot_refs) {
            IR_STATUS(measure_extra(ref.snapshot_id));
            IR_STATUS(measure_extra(ref.path));
            IR_STATUS(measure_extra(ref.digest));
            IR_STATUS(measure_extra(ref.origin_call_id));
            IR_STATUS(measure_extra(ref.coverage));
        }
    }
    auto open = [&](std::optional<std::string> const& payload,
                    std::optional<Json>& destination) -> Status {
        if (!payload)
            return {};
        Builder builder;
        builder.nodes = nodes;
        builder.depth_offset = 1;
        if (auto error = scan_json(*payload, builder, JsonScanMode::automatic))
            return error;
        if (!builder.have_root || !builder.stack.empty())
            return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
        IR_STATUS(object(builder.root));
        nodes = builder.nodes;
        destination = std::move(builder.root);
        return {};
    };
    IR_STATUS(open(input.structured_json, result.structured));
    IR_STATUS(open(input.context_delivery_json, result.context_delivery));
    return std::move(result);
}
namespace {
std::optional<EffortUpdate> parse_effort_record(Json const& raw) {
    if (!raw.is_object())
        return {};
    auto string = [&](char const* key) -> std::string const* {
        auto it = raw.find(key);
        return it == raw.end() ? nullptr : it->get_ptr<std::string const*>();
    };
    auto endpoint = string("endpoint_id"), model = string("model_id"), shape = string("wire_shape"),
         effort = string("effort");
    auto origin = raw.find("route_origin");
    if (!endpoint || !model || !shape || !effort || endpoint->empty() || model->empty() ||
        shape->empty() || effort->empty() ||
        (origin != raw.end() && !origin->is_null() && !origin->is_string()))
        return {};
    return EffortUpdate{*endpoint, *model, *shape, *effort,
                        origin != raw.end() && origin->is_string() ? origin->get<std::string>()
                                                                   : std::string{}};
}
std::optional<EffortBindingIdentity> legacy_effort_binding(Json const& raw) {
    if (!raw.is_object())
        return {};
    auto string = [&](char const* key) -> std::string const* {
        auto it = raw.find(key);
        return it == raw.end() ? nullptr : it->get_ptr<std::string const*>();
    };
    auto endpoint = string("endpoint_id"), model = string("model_id"), shape = string("wire_shape");
    if (!endpoint || !model || !shape)
        return {};
    std::string route_origin;
    if (auto origin = raw.find("route_origin"); origin != raw.end() && !origin->is_null()) {
        if (origin->is_string())
            route_origin = origin->get<std::string>();
        else if (origin->is_boolean()  ? origin->get<bool>()
                 : origin->is_number() ? origin->get<double>() != 0
                                       : !origin->empty())
            return {};
    }
    return EffortBindingIdentity{*endpoint, *model, *shape, std::move(route_origin)};
}
Status import_provider_commitments(Message& message) {
    if (message.role != Role::assistant || authored_tool_context(message))
        return {};
    auto item = message.metadata.find("committed_items");
    if (item == message.metadata.end())
        return {};
    IR_REQUIRE(std::holds_alternative<std::monostate>(message.owner.committed_items),
               "duplicate commitment record");
    Json raw = std::move(*item);
    message.metadata.erase(item);
    auto parse = [&]() -> std::optional<ProviderItemReceipts> {
        if (!raw.is_array())
            return {};
        ProviderItemReceipts out;
        std::set<std::string_view> ids;
        out.reserve(raw.size());
        for (auto const& row : raw) {
            if (!row.is_object() || row.size() != 2 || !row.contains("item_id") ||
                !row.contains("item_kind") || !row["item_id"].is_string() ||
                !row["item_kind"].is_string())
                return {};
            auto const& id = row["item_id"].get_ref<std::string const&>();
            if (id.empty() || !ids.insert(id).second)
                return {};
            auto kind = row["item_kind"].get<std::string>();
            std::optional<AssistantItemKind> typed;
            for (auto choice : {AssistantItemKind::message, AssistantItemKind::reasoning,
                                AssistantItemKind::tool_call, AssistantItemKind::unknown})
                if (kind == receipt_kind(choice))
                    typed = choice;
            if (!typed)
                return {};
            out.push_back({id, *typed});
        }
        return out;
    };
    if (auto typed = parse())
        message.owner.committed_items = std::move(*typed);
    else
        message.owner.committed_items = std::move(raw);
    return {};
}
Status import_replay_controls(Message& message) {
    if (authored_tool_context(message))
        return {};
    if (auto found = message.metadata.find("preserve_replay_for_output_recovery");
        found != message.metadata.end()) {
        IR_REQUIRE(message.controls.recovery_replay == RecoveryReplay::none &&
                       !message.owner.legacy_recovery_replay,
                   "duplicate recovery replay control");
        auto raw = std::move(*found);
        message.metadata.erase(found);
        if (raw.is_boolean() && raw.get<bool>())
            message.controls.recovery_replay = RecoveryReplay::preserve;
        else {
            message.controls.recovery_replay = RecoveryReplay::malformed;
            message.owner.legacy_recovery_replay = std::move(raw);
        }
    }
    if (message.role == Role::assistant) {
        if (auto found = message.metadata.find("protocol_tool_inventory_adapted");
            found != message.metadata.end()) {
            IR_REQUIRE(std::holds_alternative<std::monostate>(message.owner.protocol_adaptation),
                       "duplicate protocol adaptation record");
            auto raw = std::move(*found);
            message.metadata.erase(found);
            if (raw.is_boolean())
                message.owner.protocol_adaptation = raw.get<bool>();
            else
                message.owner.protocol_adaptation = std::move(raw);
        }
    }
    return {};
}
Status import_legacy_model_controls(Message& message) {
    if (authored_tool_context(message))
        return {};
    if (auto boundary = message.metadata.find("continuity_part_index");
        boundary != message.metadata.end()) {
        IR_REQUIRE(message.controls.cache_boundary == CacheBoundary::none &&
                       !message.owner.legacy_continuity_record,
                   "duplicate cache boundary record");
        auto raw = std::move(*boundary);
        message.metadata.erase(boundary);
        auto starts = legacy_continuity_starts(raw);
        if (starts)
            message.controls.cache_boundary = CacheBoundary::continuity_start;
        if (!starts || !raw.is_number_integer())
            message.owner.legacy_continuity_record.emplace(std::move(raw));
    }
    auto marker = message.metadata.find("pal_effort_update");
    if (marker == message.metadata.end())
        return {};
    IR_REQUIRE(!message.controls.has_effort(), "duplicate effort control record");
    auto raw = std::move(*marker);
    message.metadata.erase(marker);
    if (auto typed = parse_effort_record(raw)) {
        if (raw != effort_record(*typed))
            message.owner.legacy_effort_record.emplace(std::move(raw));
        message.controls.effort = std::move(*typed);
    } else {
        // Preserve old data for inspection/compaction; the model receives a
        // typed malformed state, never an invented or silently absent update.
        message.controls.effort = MalformedEffortUpdate{legacy_effort_binding(raw)};
        message.owner.legacy_effort_record.emplace(std::move(raw));
    }
    return {};
}
}
Result<Message> decode_message(Json v) {
    IR_STATUS(fields(v,
                     {"role", "parts", "message_id", "state", "semantic_kind", "prompt_region",
                      "replay", "metadata"},
                     {"instruction_scope"}));
    Message m;
    IR_ASSIGN(m.role, parse_enum(field(v, "role"), Role_names));
    IR_ASSIGN(m.message_id, id(v, "message_id"));
    IR_ASSIGN(m.state, parse_enum(field(v, "state"), State_names));
    IR_ASSIGN(m.semantic_kind, text(v, "semantic_kind"));
    IR_ASSIGN(m.prompt_region, parse_enum(field(v, "prompt_region"), Region_names));
    auto& parts = field(v, "parts");
    IR_STATUS(array(parts));
    m.parts.reserve(parts.size());
    for (auto& p : parts) {
        IR_TRY(value, decode_part(std::move(p)));
        m.parts.push_back(std::move(value));
    }
    auto& r = field(v, "replay");
    if (!r.is_null()) {
        IR_STATUS(
            fields(r, {"wire_shape", "endpoint_id", "model_id", "payload", "source_payload"}));
        Replay replay;
        IR_ASSIGN(replay.shape.value, id(r, "wire_shape"));
        IR_ASSIGN(replay.endpoint_id, id(r, "endpoint_id"));
        IR_ASSIGN(replay.model_id, id(r, "model_id"));
        IR_ASSIGN(replay.payload, take_object(r, "payload"));
        IR_ASSIGN(replay.source_payload, optional_object(r, "source_payload"));
        m.replay = std::move(replay);
    }
    IR_ASSIGN(m.metadata, take_object(v, "metadata"));
    // Explicit import of the old response diagnostic satellite. It is
    // never interpreted as provider request information.
    if (m.role == Role::assistant) {
        auto diagnostics = m.metadata.find("provider_response_metadata");
        if (diagnostics != m.metadata.end()) {
            IR_STATUS(object(*diagnostics));
            m.owner.provider_diagnostics.emplace(std::move(*diagnostics));
            m.metadata.erase(diagnostics);
        }
    }
    if (auto it = v.find("instruction_scope"); it != v.end())
        IR_ASSIGN(m.instruction_scope, parse_enum(*it, Scope_names));
    IR_STATUS(import_conversation_record(m));
    IR_STATUS(import_legacy_model_controls(m));
    IR_STATUS(import_provider_commitments(m));
    IR_STATUS(import_replay_controls(m));
    IR_STATUS(validate_message_record(m));
    return m;
}
namespace {
enum class ReplayEncoding { full, omitted };
enum class PartsEncoding { full, omitted };
// Private encoder for a value that was just checked, or belongs to an
// immutable native seal. Public authored encoders still validate first.
enum class OwnerEncoding { record, semantic };
Json encode_validated_message(MessageView m, ReplayEncoding replay_encoding,
                              PartsEncoding parts_encoding = PartsEncoding::full,
                              OwnerEncoding owner_encoding = OwnerEncoding::record) {
    Json parts = Json::array();
    if (parts_encoding == PartsEncoding::full)
        for (auto const& p : m.parts)
            parts.push_back(encode_part(p));
    Json replay = nullptr;
    if (replay_encoding == ReplayEncoding::full && m.replay)
        replay = m.read_replay([](Replay const& value) -> Json {
            return {{"wire_shape", value.shape.value},
                    {"endpoint_id", value.endpoint_id},
                    {"model_id", value.model_id},
                    {"payload", value.payload},
                    {"source_payload", nullable(value.source_payload)}};
        });
    Json v = {{"role", *name(m.role, Role_names)},
              {"parts", std::move(parts)},
              {"message_id", m.message_id},
              {"state", *name(m.state, State_names)},
              {"semantic_kind", m.semantic_kind},
              {"prompt_region", *name(m.prompt_region, Region_names)},
              {"replay", std::move(replay)},
              {"metadata", nullptr}};
    v["metadata"] =
        owner_encoding == OwnerEncoding::record ? m.legacy_owner_fields() : m.semantic_fields();
    if (m.instruction_scope != Scope::persistent)
        v["instruction_scope"] = *name(m.instruction_scope, Scope_names);
    return v;
}
}
Result<Json> encode_message(Message const& m) {
    return encode_message(MessageView(m));
}
Result<Json> encode_message(MessageView m) {
    IR_STATUS(validate_message_record(m));
    return encode_validated_message(m, ReplayEncoding::full);
}
Result<Json> encode_semantic_message(MessageView m) {
    IR_STATUS(validate_message(m));
    return encode_validated_message(m, ReplayEncoding::full, PartsEncoding::full,
                                    OwnerEncoding::semantic);
}
Result<AssistantDeltaRef> NativeValues::seal_assistant_delta(AssistantDelta delta) {
    auto checked = std::visit(
        [](auto const& value) -> Status {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, Text> || std::is_same_v<T, Reasoning>) {
                IR_REQUIRE(valid_utf8(value.text), "invalid assistant delta UTF-8");
            } else if constexpr (std::is_same_v<T, ToolCall>) {
                IR_STATUS(identifier(value.call_id));
                IR_STATUS(identifier(value.name));
                IR_REQUIRE(valid_utf8(value.call_id) && valid_utf8(value.name),
                           "invalid assistant call identity UTF-8");
                IR_STATUS(object(value.arguments));
                IR_STATUS(validate_wire_json(value.arguments));
            } else if constexpr (std::is_same_v<T, AssistantItemCommit>) {
                IR_STATUS(identifier(value.item_id));
                IR_REQUIRE(valid_utf8(value.item_id), "invalid assistant item identity UTF-8");
                IR_REQUIRE(value.kind == AssistantItemKind::message ||
                               value.kind == AssistantItemKind::reasoning ||
                               value.kind == AssistantItemKind::tool_call ||
                               value.kind == AssistantItemKind::unknown,
                           "invalid assistant item kind");
                IR_REQUIRE((value.kind == AssistantItemKind::tool_call) == bool(value.tool_call_id),
                           "invalid assistant commitment call identity");
                if (value.tool_call_id) {
                    IR_STATUS(identifier(*value.tool_call_id));
                    IR_REQUIRE(valid_utf8(*value.tool_call_id),
                               "invalid assistant commitment identity UTF-8");
                }
            }
            return {};
        },
        delta);
    if (checked)
        return *checked;
    return AssistantDeltaRef(std::make_shared<const AssistantDelta>(std::move(delta)));
}
Result<AssistantPreviewRef> NativeValues::append_assistant_preview(AssistantPreviewRef previous,
                                                                   AssistantDeltaRef delta) {
    if (!delta)
        return Error{ErrorKind::schema, "missing assistant delta"};
    AssistantPreview value = previous ? *previous : AssistantPreview{};
    if (value.sequence == std::numeric_limits<std::uint64_t>::max() ||
        value.part_count == std::numeric_limits<std::size_t>::max())
        return Error{ErrorKind::limit, "assistant preview exhausted"};
    ++value.sequence;
    std::visit(
        [&](auto const& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, Text>) {
                if (value.last != PreviewPartKind::text)
                    ++value.part_count;
                value.last = PreviewPartKind::text;
            } else if constexpr (std::is_same_v<T, Reasoning>) {
                if (value.last != PreviewPartKind::reasoning ||
                    value.last_redacted != item.redacted)
                    ++value.part_count;
                value.last = PreviewPartKind::reasoning;
                value.last_redacted = item.redacted;
            } else if constexpr (std::is_same_v<T, ToolCall>) {
                ++value.part_count;
                value.last = PreviewPartKind::tool;
                value.has_tool_calls = true;
            }
        },
        *delta);
    auto node = std::make_shared<const AssistantPreviewNode>(
        AssistantPreviewNode{1, std::move(delta), {}, {}});
    while (!value.roots.empty() && value.roots.back()->count == node->count) {
        if (node->count > std::numeric_limits<std::size_t>::max() / 2)
            return Error{ErrorKind::limit, "assistant preview extent exhausted"};
        auto left = std::move(value.roots.back());
        value.roots.pop_back();
        auto size = node->count * 2;
        node = std::make_shared<const AssistantPreviewNode>(
            AssistantPreviewNode{size, {}, std::move(left), std::move(node)});
    }
    value.roots.push_back(std::move(node));
    return AssistantPreviewRef(std::make_shared<const AssistantPreview>(std::move(value)));
}

Result<Json> encode_assistant_preview_parts(AssistantPreviewRef preview) {
    if (!preview)
        return Error{ErrorKind::schema, "missing assistant preview"};
    Message message;
    message.role = Role::assistant;
    message.message_id = "preview";
    message.state = State::in_progress;
    message.parts.reserve(preview->part_count);
    // Local immutable tree traversal; no reference escapes the pinned value.
    for (auto const& root : preview->roots) {
        std::vector<std::shared_ptr<const AssistantPreviewNode>> stack{root};
        while (!stack.empty()) {
            auto node = std::move(stack.back());
            stack.pop_back();
            if (!node->delta) {
                if (!node->left || !node->right)
                    return Error{ErrorKind::schema, "invalid assistant preview tree"};
                stack.push_back(node->right);
                stack.push_back(node->left);
                continue;
            }
            std::visit(
                [&](auto const& value) {
                    using T = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<T, Text>) {
                        if (!message.parts.empty())
                            if (auto* prior = std::get_if<Text>(&message.parts.back())) {
                                prior->text.append(value.text);
                                return;
                            }
                        message.parts.emplace_back(value);
                    } else if constexpr (std::is_same_v<T, Reasoning>) {
                        if (!message.parts.empty())
                            if (auto* prior = std::get_if<Reasoning>(&message.parts.back());
                                prior && prior->redacted == value.redacted) {
                                prior->text.append(value.text);
                                return;
                            }
                        message.parts.emplace_back(value);
                    } else if constexpr (std::is_same_v<T, ToolCall>)
                        message.parts.emplace_back(value);
                },
                *node->delta);
        }
    }
    if (message.parts.size() != preview->part_count)
        return Error{ErrorKind::schema, "assistant preview extent changed"};
    IR_TRY(encoded, encode_message(message));
    return std::move(encoded.at("parts"));
}
// Compatibility reader: walk only when the consumer asks for the commit list.
Result<Json> encode_assistant_preview_commits(AssistantPreviewRef preview) {
    if (!preview)
        return Error{ErrorKind::schema, "missing assistant preview"};
    Json items = Json::array();
    for (auto const& root : preview->roots) {
        std::vector<std::shared_ptr<const AssistantPreviewNode>> stack{root};
        while (!stack.empty()) {
            auto node = std::move(stack.back());
            stack.pop_back();
            if (!node)
                return Error{ErrorKind::schema, "invalid assistant preview tree"};
            if (!node->delta) {
                if (!node->left || !node->right)
                    return Error{ErrorKind::schema, "invalid assistant preview tree"};
                stack.push_back(node->right);
                stack.push_back(node->left);
                continue;
            }
            if (auto* item = std::get_if<AssistantItemCommit>(&*node->delta)) {
                std::string_view kind;
                switch (item->kind) {
                case AssistantItemKind::message:
                    kind = "message";
                    break;
                case AssistantItemKind::reasoning:
                    kind = "reasoning";
                    break;
                case AssistantItemKind::tool_call:
                    kind = "tool_call";
                    break;
                case AssistantItemKind::unknown:
                    kind = "unknown";
                    break;
                default:
                    return Error{ErrorKind::schema, "invalid assistant commitment kind"};
                }
                items.push_back({{"item_id", item->item_id}, {"item_kind", kind}});
            }
        }
    }
    return items;
}
Result<MessageBatch> NativeValues::seal_messages(std::vector<Message> values) {
    for (auto& m : values) {
        IR_STATUS(import_conversation_record(m));
        IR_STATUS(import_legacy_model_controls(m));
        IR_STATUS(import_provider_commitments(m));
        IR_STATUS(import_replay_controls(m));
        IR_STATUS(validate_message_record(m));
    }
    return MessageBatch(std::move(values));
}
Result<MessageBatch> decode_messages(Json v, std::size_t hint) {
    IR_STATUS(array(v));
    std::vector<Message> batch;
    batch.reserve(std::max(v.size(), std::min<std::size_t>(hint, 65536)));
    for (auto& m : v) {
        IR_TRY(value, decode_message(std::move(m)));
        batch.push_back(std::move(value));
    }
    return NativeValues::seal_messages(std::move(batch));
}
Result<Json> encode_messages(MessageBatch const& batch) {
    IR_REQUIRE(bool(batch), "missing message batch");
    Json out = Json::array();
    out.get_ref<Json::array_t&>().reserve(batch->size());
    for (auto const& m : *batch) {
        IR_TRY(value, encode_message(m));
        out.push_back(std::move(value));
    }
    return out;
}
Result<ActiveInput> NativeValues::seal_active_input(std::vector<MessageSlice> slices) {
    for (auto const& slice : slices) {
        IR_REQUIRE(bool(slice), "missing active input range");
        for (auto message : slice.view().messages())
            IR_REQUIRE(message.state == State::complete, "active input requires complete messages");
    }
    IR_TRY(value, seal_input(std::move(slices)));
    return ActiveInput(std::move(value));
}
Result<ActiveInput> NativeValues::as_active_input(FrozenInput input) {
    IR_REQUIRE(bool(input), "missing active input pin");
    for (auto slice : input->slices())
        for (auto message : slice.messages())
            IR_REQUIRE(message.state == State::complete, "active input requires complete messages");
    return ActiveInput(std::move(input));
}
Result<ActiveInput> NativeValues::join_active_input(ActiveInput left, ActiveInput right) {
    if (!left || !right)
        return Error{ErrorKind::schema, "missing active input join"};
    auto combined = append_active(left.pin(), right);
    if (auto* error = std::get_if<Error>(&combined))
        return *error;
    // Both operands already carry the complete-message seal. Rechecking
    // every previously admitted active range would defeat incremental R.
    return ActiveInput(std::move(std::get<FrozenInput>(combined)));
}
Result<FrozenInput> NativeValues::append_active(FrozenInput const& prefix,
                                                ActiveInput const& active) {
    IR_REQUIRE(prefix && active, "missing native active input");
    if (active->count > std::numeric_limits<std::size_t>::max() - prefix->count)
        return Error{ErrorKind::limit, "frozen active input size overflow"};
    if (!active->count)
        return prefix;
    auto ranges = *prefix->inventory_;
    auto const& right = *active->inventory_;
    for (auto const& range : right)
        ranges.push_back(range.subrange(0, range.count_, {}, active->selection_));
    auto inventory = MessageSlices::Inventory(
        std::make_shared<const std::vector<MessageSlice>>(std::move(ranges)));
    return FrozenInput(std::make_shared<MessageSlices const>(
        MessageSlices{std::move(inventory), prefix->count + active->count, prefix->selection_}));
}
Result<FrozenInput> NativeValues::seal_input(std::vector<MessageSlice> slices) {
    std::size_t count = 0;
    for (auto const& slice : slices) {
        IR_REQUIRE(bool(slice), "missing frozen input range");
        auto messages = slice.view().messages();
        if (messages.size() > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "frozen input size overflow"};
        for (auto const& message : messages)
            for (auto const& part : message.parts)
                IR_REQUIRE(!std::holds_alternative<ArtifactRef>(part),
                           "unresolved artifact at request boundary");
        count += messages.size();
    }
    auto inventory = MessageSlices::Inventory(
        std::make_shared<const std::vector<MessageSlice>>(std::move(slices)));
    return FrozenInput(std::make_shared<MessageSlices const>(
        MessageSlices{std::move(inventory), count, MetadataSelection::all}));
}
// Compose checked subranges of immutable owner pins. No Message or text
// is copied; a range can carry its own model-metadata and region overlay.
Result<FrozenInput> NativeValues::compose_input(std::vector<InputRange> selected) {
    std::vector<MessageSlice> ranges;
    ranges.reserve(selected.size());
    std::size_t count = 0;
    for (auto& item : selected) {
        if (item.count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "composed input size overflow"};
        if (auto* batch = std::get_if<MessageBatch>(&item.source)) {
            IR_TRY(range, MessageSlice::select(*batch, item.first, item.count));
            auto view = range.view().messages();
            for (auto const& message : view)
                for (auto const& part : message.parts)
                    IR_REQUIRE(!std::holds_alternative<ArtifactRef>(part),
                               "unresolved artifact at request boundary");
            if (item.count)
                ranges.push_back(
                    range.subrange(0, item.count, item.region, MetadataSelection::all));
        } else {
            auto const& pin = std::get<FrozenInput>(item.source);
            IR_REQUIRE(pin && item.first <= pin->count && item.count <= pin->count - item.first,
                       "invalid composed input range");
            auto skip = item.first, left = item.count;
            for (auto const& range : *pin->inventory_) {
                if (!left)
                    break;
                if (skip >= range.count_) {
                    skip -= range.count_;
                    continue;
                }
                auto take = std::min(left, range.count_ - skip);
                ranges.push_back(range.subrange(skip, take, item.region, pin->selection_));
                skip = 0;
                left -= take;
            }
            IR_REQUIRE(!left, "composed input extent mismatch");
        }
        count += item.count;
    }
    auto inventory = MessageSlices::Inventory(
        std::make_shared<const std::vector<MessageSlice>>(std::move(ranges)));
    return FrozenInput(std::make_shared<MessageSlices const>(
        MessageSlices{std::move(inventory), count, MetadataSelection::all}));
}
// Splice one sealed batch into a logical input. Only its own parts need
// admission. The original immutable inventory was checked by seal_input.
Result<FrozenInput> NativeValues::insert_input(FrozenInput const& source, std::size_t position,
                                               MessageBatch addition) {
    IR_REQUIRE(source && source->selection_ == MetadataSelection::all,
               "invalid frozen insertion position");
    return splice_input(source, position, std::move(addition));
}
Result<FrozenInput> NativeValues::splice_input(FrozenInput const& source, std::size_t position,
                                               MessageBatch addition) {
    IR_REQUIRE(source && position <= source->count, "invalid frozen insertion position");
    IR_REQUIRE(addition && !addition->empty(), "missing inserted messages");
    if (addition->size() > std::numeric_limits<std::size_t>::max() - source->count)
        return Error{ErrorKind::limit, "frozen input size overflow"};
    for (auto const& message : *addition)
        for (auto const& part : message.parts)
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(part),
                       "unresolved artifact at request boundary");
    std::vector<MessageSlice> ranges;
    ranges.reserve(source->inventory_->size() + 2);
    auto at = source->inventory_->begin();
    for (; at != source->inventory_->end() && position >= at->count_; ++at) {
        position -= at->count_;
        ranges.push_back(*at);
    }
    if (position)
        ranges.push_back(at->subrange(0, position, {}, source->selection_));
    ranges.push_back(MessageSlice(addition, 0, addition->size()));
    if (position) {
        ranges.push_back(at->subrange(position, at->count_ - position, {}, source->selection_));
        ++at;
    }
    ranges.insert(ranges.end(), at, source->inventory_->end());
    auto inventory = MessageSlices::Inventory(
        std::make_shared<const std::vector<MessageSlice>>(std::move(ranges)));
    return FrozenInput(std::make_shared<const MessageSlices>(
        MessageSlices{std::move(inventory), source->count + addition->size(), source->selection_}));
}
Result<FrozenInput> NativeValues::model_input(FrozenInput const& source) {
    IR_REQUIRE(bool(source), "missing frozen model input");
    if (source->selection_ == MetadataSelection::model)
        return source;
    return FrozenInput(std::make_shared<MessageSlices const>(
        MessageSlices{source->inventory_, source->count, MetadataSelection::model}));
}
Result<FrozenLeftRef> NativeValues::seal_left(LeftStamp stamp, MessageBatch segment,
                                              FrozenLeftRef parent) {
    IR_STATUS(identifier(stamp.incarnation));
    IR_STATUS(identifier(stamp.cut_id));
    IR_REQUIRE(bool(segment), "missing frozen segment");
    std::size_t count = segment->size(), depth = 1;
    if (parent) {
        IR_REQUIRE(!segment->empty(), "empty left promotion");
        Status prior_status;
        parent->read([&](FrozenLeftData const& prior) {
            if (stamp.incarnation != prior.stamp.incarnation ||
                stamp.left_generation != prior.stamp.left_generation ||
                stamp.cut_revision <= prior.stamp.cut_revision ||
                stamp.cut_id == prior.stamp.cut_id) {
                prior_status = Error{ErrorKind::schema, "stale left promotion"};
                return;
            }
            if (prior.depth >= 4096 ||
                count > std::numeric_limits<std::size_t>::max() - prior.message_count) {
                prior_status = Error{ErrorKind::limit, "frozen left bound"};
                return;
            }
            count += prior.message_count;
            depth += prior.depth;
        });
        IR_STATUS(prior_status);
    }
    // The owner must already hold the L1 cut authority; this checks the
    // closed effective-message contract once per newly frozen segment.
    std::set<std::string_view> ids;
    std::map<std::string_view, std::string_view> pending;
    for (auto const& m : *segment) {
        // A complete scoped instruction is an immutable IR value as well.
        // Endpoint admission, not freezing, selects whether it is projected.
        IR_REQUIRE(m.state == State::complete, "unclosed frozen message");
        IR_REQUIRE(ids.insert(m.message_id).second, "duplicate frozen segment identity");
        bool has_calls = false;
        for (auto const& part : m.parts) {
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(part), "unresolved frozen artifact");
            if (auto* call = std::get_if<ToolCall>(&part)) {
                if (!has_calls) {
                    IR_REQUIRE(pending.empty(), "overlapping frozen tool batch");
                    has_calls = true;
                }
                IR_REQUIRE(pending.emplace(call->call_id, call->name).second,
                           "duplicate frozen tool call");
            } else if (auto* result = std::get_if<ToolResult>(&part)) {
                auto it = pending.find(result->call_id);
                IR_REQUIRE(it != pending.end() && it->second == result->name,
                           "orphan frozen tool result");
                pending.erase(it);
            }
        }
    }
    IR_REQUIRE(pending.empty(), "unfinished frozen tool batch");
    return FrozenLeftRef(std::make_shared<const FrozenLeft>(
        FrozenLeftData{std::move(stamp), std::move(parent), std::move(segment), count, depth}));
}
namespace {
Status validate_request(Request const& request) {
    IR_REQUIRE(bool(request.messages), "missing message batch");
    IR_REQUIRE(!(request.left && request.frozen_input), "conflicting frozen prefixes");
    for (auto const& m : *request.messages)
        for (auto const& p : m.parts)
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(p),
                       "unresolved artifact at request boundary");
    return validate_policy(request.policy);
}
}
namespace {
Result<ToolDefinition> decode_tool_definition(Json& t) {
    IR_STATUS(fields(t, {"name", "description", "input_schema"}));
    ToolDefinition tool;
    IR_ASSIGN(tool.name, id(t, "name"));
    IR_ASSIGN(tool.description, text(t, "description"));
    IR_ASSIGN(tool.input_schema, take_object(t, "input_schema"));
    return tool;
}
}
Result<ToolBatch> NativeValues::seal_tools(std::vector<ToolDefinition> tools) {
    std::set<std::string_view> names;
    for (auto const& tool : tools) {
        IR_STATUS(identifier(tool.name));
        names.insert(tool.name);
        IR_STATUS(object(tool.input_schema));
    }
    bool unique_names = names.size() == tools.size();
    return ToolBatch(
        std::make_shared<const ToolSurface>(ToolSurface{std::move(tools), unique_names}));
}
Result<ToolBatch> NativeValues::seal_provider_tools(std::vector<std::string> contracts) {
    std::vector<ToolDefinition> tools;
    tools.reserve(contracts.size());
    for (auto const& bytes : contracts) {
        IR_TRY(provider, parse_json(bytes));
        IR_STATUS(fields(provider, {"type", "function"}));
        IR_REQUIRE(field(provider, "type") == "function", "invalid frozen tool type");
        IR_TRY(tool, decode_tool_definition(field(provider, "function")));
        IR_REQUIRE(tools.empty() || tools.back().name < tool.name, "unordered frozen tool names");
        tools.push_back(std::move(tool));
    }
    return ToolBatch(std::make_shared<const ToolSurface>(ToolSurface{std::move(tools), true}));
}
Result<RequestRef> NativeValues::seal_request(Request request) {
    IR_STATUS(validate_request(request));
    return RequestRef(std::make_shared<const Request>(std::move(request)));
}
Result<RequestRef> decode_request(Json v, std::size_t hint) {
    return decode_request_with_prefix(std::move(v), {}, hint);
}
Result<RequestRef> decode_request_with_prefix(Json v, MessageBatch prefix, std::size_t hint) {
    return decode_request_with_tools(std::move(v), std::move(prefix), {}, hint);
}
Result<RequestRef> decode_request_with_tools(Json v, MessageBatch prefix, ToolBatch frozen,
                                             std::size_t hint) {
    return decode_request_with_input(std::move(v), std::move(prefix), std::move(frozen), {}, hint);
}
Result<RequestRef> decode_request_with_input(Json v, MessageBatch prefix, ToolBatch frozen,
                                             FrozenInput input, std::size_t hint) {
    return decode_request_with_policy(std::move(v), std::move(prefix), std::move(frozen),
                                      std::move(input), {}, hint);
}
Result<RequestRef> decode_request_with_policy(Json v, MessageBatch prefix, ToolBatch frozen,
                                              FrozenInput input,
                                              std::optional<ResolvedPolicy> policy,
                                              std::size_t hint, ActiveInput active) {
    IR_REQUIRE(!input || !prefix, "conflicting native input pins");
    IR_REQUIRE(!active || !prefix, "conflicting native active pins");
    IR_STATUS(fields(v, {"messages", "tools", "policy", "model_hint", "logical_scope_id",
                         "metadata", "request_instructions"}));
    Request request;
    request.frozen_input = std::move(input);
    request.active_input = std::move(active);
    auto& suffix = field(v, "messages");
    IR_STATUS(array(suffix));
    if (prefix && suffix.empty())
        request.messages = std::move(prefix);
    else {
        IR_ASSIGN(request.messages, decode_messages(std::move(suffix), hint));
        if (prefix && !prefix->empty()) {
            if (request.messages->size() > std::numeric_limits<std::size_t>::max() - prefix->size())
                return Error{ErrorKind::limit, "request right message count overflow"};
            std::vector<Message> combined;
            combined.reserve(prefix->size() + request.messages->size());
            combined.insert(combined.end(), prefix->begin(), prefix->end());
            combined.insert(combined.end(), request.messages->begin(), request.messages->end());
            IR_ASSIGN(request.messages, NativeValues::seal_messages(std::move(combined)));
        }
    }
    auto& tools = field(v, "tools");
    IR_STATUS(array(tools));
    if (frozen) {
        IR_REQUIRE(tools.empty(), "conflicting frozen and inline tools");
        request.tools = std::move(frozen);
    } else if (!tools.empty()) {
        std::vector<ToolDefinition> decoded;
        decoded.reserve(tools.size());
        for (auto& t : tools) {
            IR_TRY(tool, decode_tool_definition(t));
            decoded.push_back(std::move(tool));
        }
        IR_ASSIGN(request.tools, NativeValues::seal_tools(std::move(decoded)));
    }
    IR_ASSIGN(request.policy, decode_policy(std::move(field(v, "policy")), policy));
    IR_ASSIGN(request.model_hint, optional_text(v, "model_hint"));
    IR_ASSIGN(request.logical_scope_id, text(v, "logical_scope_id"));
    // The legacy record's local data cannot become semantic request input.
    // Validate its container at the old format boundary, not in a shape.
    IR_STATUS(object(field(v, "metadata")));
    IR_ASSIGN(request.request_instructions, text(v, "request_instructions"));
    return NativeValues::seal_request(std::move(request));
}
namespace {
Result<Json> encode_request_impl(Request const& request, OwnerEncoding owner_encoding) {
    auto encode = [owner_encoding](MessageView message) {
        return owner_encoding == OwnerEncoding::record ? encode_message(message)
                                                       : encode_semantic_message(message);
    };
    IR_STATUS(validate_request(request));
    Json tools = Json::array();
    for (auto const& t : tool_definitions(request.tools))
        tools.push_back(
            {{"name", t.name}, {"description", t.description}, {"input_schema", t.input_schema}});
    // Explicit compatibility/debug boundary: flattening here is deliberate.
    // Native generation does not call this function for L/R requests.
    Json messages = Json::array();
    auto count = request.messages->size();
    if (request.left) {
        auto left_count =
            request.left->read([](FrozenLeftData const& data) { return data.message_count; });
        if (left_count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += left_count;
    }
    if (request.frozen_input) {
        if (request.frozen_input->count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += request.frozen_input->count;
    }
    if (request.active_input) {
        if (request.active_input->count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += request.active_input->count;
    }
    messages.get_ref<Json::array_t&>().reserve(count);
    if (request.frozen_input)
        for (auto const& slice : request.frozen_input->slices())
            for (auto const& m : slice.messages()) {
                IR_TRY(value, encode(m));
                messages.push_back(std::move(value));
            }
    if (request.left) {
        std::vector<FrozenLeftRef> chain;
        for (auto left = request.left; left;
             left = left->read([](FrozenLeftData const& data) { return data.parent; }))
            chain.push_back(left);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            // The owning immutable batch is explicitly allowed to escape the
            // scoped read; no borrowed error/view escapes the lease.
            auto segment = (*it)->read([](FrozenLeftData const& data) { return data.segment; });
            for (auto const& m : *segment) {
                IR_TRY(value, encode(m));
                messages.push_back(std::move(value));
            }
        }
    }
    if (request.active_input)
        for (auto const& slice : request.active_input->slices())
            for (auto const& m : slice.messages()) {
                IR_TRY(value, encode(m));
                messages.push_back(std::move(value));
            }
    for (auto const& m : *request.messages) {
        IR_TRY(value, encode(m));
        messages.push_back(std::move(value));
    }
    return Json{{"messages", std::move(messages)},
                {"tools", std::move(tools)},
                {"policy", encode_policy(request.policy)},
                {"model_hint", nullable(request.model_hint)},
                {"logical_scope_id", request.logical_scope_id},
                {"metadata", Json::object()},
                {"request_instructions", request.request_instructions}};
}
}
Result<Json> encode_request(Request const& request) {
    return encode_request_impl(request, OwnerEncoding::semantic);
}
Result<LegacyRequestRecord> decode_request_record(Json v, std::size_t hint) {
    IR_REQUIRE(v.is_object() && v.contains("metadata"), "missing legacy request metadata");
    IR_TRY(owner, take_object(v, "metadata"));
    v["metadata"] = Json::object();
    IR_TRY(semantic, decode_request(std::move(v), hint));
    return LegacyRequestRecord{std::move(semantic), std::move(owner)};
}
Result<Json> encode_request_record(Request const& request, Json owner_metadata) {
    IR_STATUS(object(owner_metadata));
    IR_TRY(value, encode_request_impl(request, OwnerEncoding::record));
    value["metadata"] = std::move(owner_metadata);
    return value;
}
namespace {
Result<std::int64_t> integer(Json& j) {
    if (j.is_number_unsigned()) {
        auto u = j.get<std::uint64_t>();
        IR_REQUIRE(u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()),
                   "IR integer overflow");
        return static_cast<std::int64_t>(u);
    }
    IR_REQUIRE(j.is_number_integer(), "expected IR integer");
    return j.get<std::int64_t>();
}
Result<CounterValue> number(Json& j) {
    if (j.is_number_unsigned())
        return CounterValue{j.get<std::uint64_t>()};
    if (j.is_number_integer())
        return CounterValue{j.get<std::int64_t>()};
    IR_REQUIRE(j.is_number_float(), "expected IR number");
    auto x = j.get<double>();
    IR_REQUIRE(std::isfinite(x), "nonfinite IR number");
    return CounterValue{x};
}
Result<Usage> decode_usage(Json v) {
    IR_STATUS(fields(v, {"input_tokens", "uncached_input_tokens", "cached_input_tokens",
                         "cache_write_input_tokens", "output_tokens", "reasoning_tokens",
                         "reasoning_tokens_reported", "cost", "reported", "usage_anomaly",
                         "reported_fields", "raw_counters", "raw_input_tokens", "input_accounting",
                         "final"}));
    Usage u;
    IR_ASSIGN(u.input_tokens, integer(field(v, "input_tokens")));
    IR_ASSIGN(u.uncached_input_tokens, integer(field(v, "uncached_input_tokens")));
    IR_ASSIGN(u.cached_input_tokens, integer(field(v, "cached_input_tokens")));
    IR_ASSIGN(u.cache_write_input_tokens, integer(field(v, "cache_write_input_tokens")));
    IR_ASSIGN(u.output_tokens, integer(field(v, "output_tokens")));
    IR_ASSIGN(u.reasoning_tokens, integer(field(v, "reasoning_tokens")));
    IR_ASSIGN(u.reasoning_tokens_reported, boolean(v, "reasoning_tokens_reported"));
    auto& cost = field(v, "cost");
    IR_REQUIRE(cost.is_number(), "invalid cost");
    u.cost = cost.get<double>();
    IR_REQUIRE(std::isfinite(u.cost), "nonfinite cost");
    IR_ASSIGN(u.reported, boolean(v, "reported"));
    IR_ASSIGN(u.usage_anomaly, text(v, "usage_anomaly"));
    IR_ASSIGN(u.reported_fields, texts(v, "reported_fields"));
    auto& counters = field(v, "raw_counters");
    IR_STATUS(array(counters));
    u.raw_counters.reserve(counters.size());
    for (auto& c : counters) {
        IR_STATUS(array(c));
        IR_REQUIRE(c.size() == 2, "invalid raw counter");
        IR_TRY(key, text(c[0]));
        IR_TRY(value, number(c[1]));
        u.raw_counters.push_back({std::move(key), std::move(value)});
    }
    auto& raw = field(v, "raw_input_tokens");
    if (!raw.is_null())
        IR_ASSIGN(u.raw_input_tokens, integer(raw));
    IR_ASSIGN(u.input_accounting, text(v, "input_accounting"));
    IR_ASSIGN(u.final, boolean(v, "final"));
    return u;
}
Json encode_usage(Usage const& u) {
    Json raw = Json::array();
    for (auto const& c : u.raw_counters)
        raw.push_back(Json::array({c.name, std::visit([](auto n) -> Json { return n; }, c.value)}));
    return {{"input_tokens", u.input_tokens},
            {"uncached_input_tokens", u.uncached_input_tokens},
            {"cached_input_tokens", u.cached_input_tokens},
            {"cache_write_input_tokens", u.cache_write_input_tokens},
            {"output_tokens", u.output_tokens},
            {"reasoning_tokens", u.reasoning_tokens},
            {"reasoning_tokens_reported", u.reasoning_tokens_reported},
            {"cost", u.cost},
            {"reported", u.reported},
            {"usage_anomaly", u.usage_anomaly},
            {"reported_fields", u.reported_fields},
            {"raw_counters", std::move(raw)},
            {"raw_input_tokens", nullable(u.raw_input_tokens)},
            {"input_accounting", u.input_accounting},
            {"final", u.final}};
}
} // namespace
Json encode_usage_facts(Usage const& usage) {
    return encode_usage(usage);
}
namespace {
Status validate_response(Response const& response) {
    IR_STATUS(validate_message_record(response.message));
    IR_REQUIRE(response.message.role == Role::assistant, "non-assistant response");
    IR_STATUS(valid_enum(response.finish_reason, Finish_names));
    IR_REQUIRE(std::isfinite(response.usage.cost), "nonfinite cost");
    for (auto const& raw : response.usage.raw_counters) {
        IR_REQUIRE(!raw.value.valueless_by_exception(), "invalid raw counter");
        if (auto* d = std::get_if<double>(&raw.value))
            IR_REQUIRE(std::isfinite(*d), "nonfinite raw counter");
    }
    return {};
}
}
Result<WireUnitBatchRef> NativeValues::seal_wire_units(std::vector<WireUnit> units) {
    if (units.empty() || units.size() == std::numeric_limits<std::size_t>::max() ||
        std::any_of(units.begin(), units.end(), [](auto const& unit) {
            return unit.region > WireComponent::unknown || unit.digest.bytes == 0;
        }))
        return Error{ErrorKind::schema, "invalid native wire unit batch"};
    return WireUnitBatchRef(std::make_shared<const WireUnitBatch>(std::move(units)));
}
Result<WireDescriptionRef> NativeValues::seal_wire_description(WireDescriptionData data) {
    std::uint64_t count = 0, non_dynamic = 0;
    for (auto const& slice : data.slices) {
        if (!slice.batch || slice.begin >= slice.end || slice.end > slice.batch->size() ||
            slice.size() > std::numeric_limits<std::uint64_t>::max() - count)
            return Error{ErrorKind::schema, "invalid native wire unit slice"};
        count += slice.size();
        non_dynamic += slice.non_dynamic(slice.begin, slice.end);
    }
    if (data.count != count || data.non_dynamic != non_dynamic ||
        std::any_of(data.components.begin(), data.components.end(),
                    [](auto const& item) { return item.bytes < 2; }))
        return Error{ErrorKind::schema, "invalid native wire description extent"};
    return WireDescriptionRef(std::make_shared<const WireDescription>(std::move(data)));
}
Result<ResponseRef> NativeValues::seal_response(Response response) {
    IR_STATUS(import_conversation_record(response.message));
    IR_STATUS(import_provider_commitments(response.message));
    IR_STATUS(import_replay_controls(response.message));
    IR_STATUS(validate_response(response));
    return ResponseRef(std::make_shared<const Response>(std::move(response)));
}
Result<ResponseRef> decode_response(Json v) {
    IR_STATUS(fields(v, {"message", "finish_reason", "usage", "provider_response_count",
                         "provider_generation_id", "returned_model", "actual_provider",
                         "service_tier", "reasoning_context", "attempt_ids"}));
    Response r;
    IR_ASSIGN(r.message, decode_message(std::move(field(v, "message"))));
    IR_ASSIGN(r.finish_reason, parse_enum(field(v, "finish_reason"), Finish_names));
    IR_ASSIGN(r.usage, decode_usage(std::move(field(v, "usage"))));
    IR_ASSIGN(r.provider_response_count, natural(v, "provider_response_count"));
    IR_ASSIGN(r.provider_generation_id, text(v, "provider_generation_id"));
    IR_ASSIGN(r.returned_model, text(v, "returned_model"));
    IR_ASSIGN(r.actual_provider, text(v, "actual_provider"));
    IR_ASSIGN(r.service_tier, text(v, "service_tier"));
    IR_ASSIGN(r.reasoning_context, text(v, "reasoning_context"));
    IR_ASSIGN(r.attempt_ids, texts(v, "attempt_ids"));
    return NativeValues::seal_response(std::move(r));
}
namespace {
Json encode_validated_response(Response const& r, ReplayEncoding replay_encoding,
                               PartsEncoding parts_encoding = PartsEncoding::full) {
    auto message = encode_validated_message(r.message, replay_encoding, parts_encoding);
    return Json{{"message", std::move(message)},
                {"finish_reason", *name(r.finish_reason, Finish_names)},
                {"usage", encode_usage(r.usage)},
                {"provider_response_count", r.provider_response_count},
                {"provider_generation_id", r.provider_generation_id},
                {"returned_model", r.returned_model},
                {"actual_provider", r.actual_provider},
                {"service_tier", r.service_tier},
                {"reasoning_context", r.reasoning_context},
                {"attempt_ids", r.attempt_ids}};
}
}
Result<Json> encode_response(Response const& r) {
    IR_STATUS(validate_response(r));
    return encode_validated_response(r, ReplayEncoding::full);
}
Result<ResponseFacts> encode_response_facts(ResponseRef response) {
    IR_REQUIRE(response && response->message.replay, "missing response replay facts");
    auto semantic = encode_validated_response(*response, ReplayEncoding::omitted);
    auto const& replay = *response->message.replay;
    return ResponseFacts{
        std::move(semantic),
        {replay.shape, replay.endpoint_id, replay.model_id, replay.source_payload.has_value()}};
}
std::optional<std::string_view> finish_name(Finish value) noexcept {
    return name(value, Finish_names);
}
Result<ClassifiedTerminalIndex> encode_classified_terminal_index(ResponseRef response) {
    IR_REQUIRE(response && response->message.replay, "missing terminal replay facts");
    auto semantic =
        encode_validated_response(*response, ReplayEncoding::omitted, PartsEncoding::omitted);
    auto const& replay = *response->message.replay;
    TerminalPartsIndex facts;
    bool nonblank = false;
    auto const& parts = response->message.parts;
    facts.count = parts.size();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (auto* text = std::get_if<Text>(&parts[i])) {
            facts.answer_bytes += text->text.size();
            if (!nonblank)
                nonblank = utf8::first_nonspace(text->text) != text->text.size();
        } else if (auto* thought = std::get_if<Reasoning>(&parts[i]))
            facts.reasoning_bytes += thought->text.size();
        else if (auto* call = std::get_if<ToolCall>(&parts[i])) {
            IR_REQUIRE(
                std::none_of(facts.calls.begin(), facts.calls.end(),
                             [&](auto const& prior) { return prior.call_id == call->call_id; }),
                "duplicate native terminal tool identity");
            facts.calls.push_back({call->call_id, i});
        }
    }
    return ClassifiedTerminalIndex{
        {std::move(semantic),
         {replay.shape, replay.endpoint_id, replay.model_id, replay.source_payload.has_value()},
         std::move(facts)},
        nonblank};
}
Result<TerminalIndex> encode_terminal_index(ResponseRef response) {
    IR_TRY(classified, encode_classified_terminal_index(std::move(response)));
    return std::move(classified.index);
}
Result<TerminalFacts> encode_terminal_facts(ResponseRef response) {
    IR_TRY(index, encode_terminal_index(response));
    TerminalPartsFacts facts{index.parts.count, {}, {}, std::move(index.parts.calls)};
    facts.text.reserve(index.parts.answer_bytes);
    facts.reasoning.reserve(index.parts.reasoning_bytes);
    for (auto const& part : response->message.parts) {
        if (auto* text = std::get_if<Text>(&part))
            facts.text += text->text;
        else if (auto* thought = std::get_if<Reasoning>(&part))
            facts.reasoning += thought->text;
    }
    return TerminalFacts{std::move(index.semantic), std::move(index.replay), std::move(facts)};
}
Result<bool> response_replay_contains(ResponseRef response, ReplayMember member,
                                      std::string_view key) {
    IR_REQUIRE(response && response->message.replay, "missing native response replay");
    auto const& replay = *response->message.replay;
    if (member == ReplayMember::canonical)
        return replay.payload.contains(key);
    IR_REQUIRE(member == ReplayMember::source && replay.source_payload,
               "missing native response replay source");
    return replay.source_payload->contains(key);
}
Result<Json> read_response_parts(ResponseRef response) {
    IR_REQUIRE(response, "missing native response pin");
    Json parts = Json::array();
    for (auto const& part : response->message.parts)
        parts.push_back(encode_part(part));
    return parts;
}
Result<Json> read_response_tool_call(ResponseRef response, std::size_t index, std::string call_id) {
    return visit_response_tool_call(std::move(response), index, call_id, encode_tool_call);
}
#undef IR_REQUIRE
#undef IR_STATUS
#undef IR_TRY
#undef IR_ASSIGN
} // namespace pal::native_v1::ir
