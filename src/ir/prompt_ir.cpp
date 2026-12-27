#if defined(PAL_NATIVE_REQUIRE_IR_NOEXCEPT) && defined(__cpp_exceptions)
#error "Native IR must compile with exceptions disabled"
#endif
#include "pal_native/prompt_ir.hpp"
#include "pal_native/transfer.hpp"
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
    if (std::holds_alternative<Error>(name##_result))                                              \
        return std::get<Error>(transfer::move(name##_result));                                     \
    auto name = std::get<0>(transfer::move(name##_result))

// The SAX parser owns parser progress. The sink retains order and refuses
// bounds/duplicate fields with the SAX boolean contract. No throw on input.
// The common IR library owns exactly one scalar lexer instantiation. The
// shape compiler and ordinary DOM builder consume the same token contract.
struct ScalarLexer final {
    using string_t = Json::string_t;
    using number_float_t = Json::number_float_t;
    using number_integer_t = Json::number_integer_t;
    using number_unsigned_t = Json::number_unsigned_t;
    lease::access::exclusive_access<JsonTokenSink> sink;
    explicit ScalarLexer(lease::access::exclusive_access<JsonTokenSink> consumer)
        : sink(transfer::move(consumer)) {}
    bool null() {
        return sink->null();
    }
    bool boolean(bool value) {
        return sink->boolean(value);
    }
    bool number_integer(number_integer_t value) {
        return sink->number_integer(value);
    }
    bool number_unsigned(number_unsigned_t value) {
        return sink->number_unsigned(value);
    }
    bool number_float(number_float_t value, std::string_view lexical) {
        return sink->number_float(value, lexical);
    }
    bool string(string_t value) {
        return sink->string(transfer::move(value));
    }
    bool binary(Json::binary_t) {
        return false;
    }
    bool start_object(std::size_t size) {
        return sink->start_object(size);
    }
    bool key(string_t value) {
        return sink->key(transfer::move(value));
    }
    bool end_object() {
        return sink->end_object();
    }
    bool start_array(std::size_t size) {
        return sink->start_array(size);
    }
    bool end_array() {
        return sink->end_array();
    }
    Status error() const noexcept {
        return sink.borrow_ro()->error();
    }
    template <class Error> bool parse_error(std::size_t, std::string_view, Error) {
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
        failure.emplace(Error{kind, message});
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
            root.swap(value);
            return &root;
        }
        auto* frame = &stack.back();
        if (frame->value->is_array()) {
            frame->value->push_back(transfer::move(value));
            return &frame->value->back();
        }
        if (!frame->key || frame->value->contains(*frame->key)) {
            reject(ErrorKind::schema, "duplicate or missing JSON key");
            return nullptr;
        }
        auto* slot = &(*frame->value)[*frame->key];
        frame->key.reset();
        slot->swap(value);
        return slot;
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
    bool number_float(number_float_t value, std::string_view token) override {
        if (!std::isfinite(value) || token.find_first_of(".eE") == token.npos)
            return reject(ErrorKind::schema, "JSON number outside native range");
        return add(value) != nullptr;
    }
    bool string(string_t value) override {
        return add(transfer::move(value)) != nullptr;
    }
    bool push(Json value) {
        if (stack.size() >= 128 - depth_offset)
            return reject(ErrorKind::limit, "IR JSON depth limit");
        auto* child = add(transfer::move(value));
        if (!child)
            return false;
        stack.push_back({child, {}});
        return true;
    }
    bool start_object(std::size_t) override {
        return push(Json::object());
    }
    bool key(string_t value) override {
        stack.back().key.emplace(transfer::move(value));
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
template <class E> using EnumNames = std::span<std::pair<E, std::string_view> const>;
#define ENUM_TABLE(Type, ...)                                                                      \
    constexpr auto Type##_table = std::to_array<std::pair<Type, std::string_view>>({__VA_ARGS__}); \
    constexpr EnumNames<Type> Type##_names {                                                       \
        Type##_table                                                                               \
    }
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
Status object(Json const* j) {
    IR_REQUIRE(j->is_object(), "expected IR object");
    return {};
}
Status array(Json const* j) {
    IR_REQUIRE(j->is_array(), "expected IR array");
    return {};
}
Result<std::string> take_string(Json* v) {
    IR_REQUIRE(v->is_string(), "expected IR string");
    return std::exchange(*v->get_ptr<std::string*>(), {});
}
Status identifier(std::string_view value) {
    IR_REQUIRE(value.find_first_not_of(" \t\r\n\v\f") != value.npos, "empty IR identity");
    return {};
}
Result<std::uint64_t> natural_value(Json* v) {
    if (v->is_number_unsigned())
        return v->get<std::uint64_t>();
    IR_REQUIRE(v->is_number_integer(), "expected IR integer");
    auto n = v->get<std::int64_t>();
    IR_REQUIRE(n >= 0, "negative IR integer");
    return static_cast<std::uint64_t>(n);
}

// Own the mutable decode document until the entire record is admitted.
// Scalar reads detach their values, nested records consume one field.
struct RecordReader {
    Json source;
    Json take(char const* key) {
        return std::exchange(*field(key), {});
    }
    Status fields(std::initializer_list<std::string_view> required,
                  std::initializer_list<std::string_view> optional = {}) {
        IR_STATUS(object(&source));
        for (auto key : required)
            IR_REQUIRE(source.contains(key), "missing IR field");
        for (auto it = source.begin(); it != source.end(); ++it)
            IR_REQUIRE(std::find(required.begin(), required.end(), it.key()) != required.end() ||
                           std::find(optional.begin(), optional.end(), it.key()) != optional.end(),
                       "unknown IR field");
        return {};
    }
    Status request_fields() {
        return fields({"messages", "tools", "policy", "model_hint", "logical_scope_id", "metadata",
                       "request_instructions"});
    }
    // Only used after fields() has established this required key.
    Json* field(char const* key) {
        return &*source.find(key);
    }
    Result<std::string> text(char const* k) {
        return take_string(field(k));
    }
    Result<std::string> id(char const* k) {
        IR_TRY(v, text(k));
        IR_STATUS(identifier(v));
        return v;
    }
    Result<std::optional<std::string>> optional_text(char const* k) {
        auto* v = field(k);
        if (v->is_null())
            return std::optional<std::string>{};
        IR_TRY(value, take_string(v));
        return std::optional<std::string>(transfer::move(value));
    }
    Result<Json> take_object(char const* k) {
        auto* v = field(k);
        IR_STATUS(object(v));
        return std::exchange(*v, {});
    }
    Result<std::optional<Json>> optional_object(char const* k) {
        auto* v = field(k);
        if (v->is_null())
            return std::optional<Json>{};
        IR_STATUS(object(v));
        return std::optional<Json>(std::exchange(*v, {}));
    }
    Result<bool> boolean(char const* k) {
        auto* v = field(k);
        IR_REQUIRE(v->is_boolean(), "expected IR boolean");
        return v->get<bool>();
    }
    Result<std::uint64_t> natural(char const* k, bool positive = false) {
        IR_TRY(n, natural_value(field(k)));
        IR_REQUIRE(!positive || n, "nonpositive IR bound");
        return n;
    }
    Result<std::vector<std::string>> texts(char const* k) {
        auto* v = field(k);
        IR_STATUS(array(v));
        std::vector<std::string> out;
        out.reserve(v->size());
        for (auto item = v->begin(); item != v->end(); ++item) {
            IR_TRY(value, take_string(&*item));
            out.push_back(transfer::move(value));
        }
        return out;
    }
};
template <class E> Result<E> parse_enum(Json* v, EnumNames<E> names) {
    IR_REQUIRE(v->is_string(), "expected IR enum");
    auto* s = v->get_ptr<std::string const*>();
    for (auto entry : names)
        if (*s == entry.second)
            return entry.first;
    return Error{ErrorKind::schema, "unknown IR enum value"};
}
template <class E> std::optional<std::string_view> name(E value, EnumNames<E> names) {
    for (auto entry : names)
        if (value == entry.first)
            return entry.second;
    return {};
}
template <class E> Status valid_enum(E value, EnumNames<E> names) {
    IR_REQUIRE(name(value, names).has_value(), "invalid IR enum value");
    return {};
}
template <class T> Json nullable(std::optional<T> const* v) {
    return *v ? Json(**v) : Json(nullptr);
}
Result<SnapshotRef> snapshot(Json document) {
    RecordReader v{transfer::move(document)};
    IR_STATUS(
        v.fields({"snapshot_id", "path", "digest", "size_bytes", "origin_call_id", "coverage"}));
    IR_TRY(snapshot_id, v.id("snapshot_id"));
    IR_TRY(path, v.text("path"));
    IR_TRY(digest, v.text("digest"));
    IR_TRY(size, v.natural("size_bytes"));
    IR_TRY(origin, v.text("origin_call_id"));
    IR_TRY(coverage, v.text("coverage"));
    return SnapshotRef{transfer::move(snapshot_id), transfer::move(path),
                       transfer::move(digest),      size,
                       transfer::move(origin),      transfer::move(coverage)};
}
Json encode_snapshot(SnapshotRef const* v) {
    return {{"snapshot_id", v->snapshot_id},
            {"path", v->path},
            {"digest", v->digest},
            {"size_bytes", v->size_bytes},
            {"origin_call_id", v->origin_call_id},
            {"coverage", v->coverage}};
}
Result<Part> decode_part(Json document) {
    RecordReader v{transfer::move(document)};
    IR_REQUIRE(v.source.is_object(), "expected IR object");
    auto it = v.source.find("kind");
    IR_REQUIRE(it != v.source.end() && it->is_string(), "expected IR part kind");
    auto kind = it->get<std::string>();
    if (kind == "text") {
        IR_STATUS(v.fields({"kind", "text"}));
        IR_TRY(value, v.text("text"));
        return Part{Text{transfer::move(value)}};
    }
    if (kind == "image") {
        IR_STATUS(v.fields({"kind", "source", "media_type"}));
        IR_TRY(source, v.text("source"));
        IR_TRY(media, v.optional_text("media_type"));
        return Part{Image{transfer::move(source), transfer::move(media)}};
    }
    if (kind == "artifact_ref") {
        IR_STATUS(v.fields({"kind", "artifact_id", "artifact_kind", "file_name", "summary",
                            "status", "available_actions"}));

        IR_TRY(artifact_id, v.id("artifact_id"));
        IR_TRY(kind, v.text("artifact_kind"));
        IR_TRY(file_name, v.text("file_name"));
        IR_TRY(summary, v.text("summary"));
        IR_TRY(status, v.text("status"));
        IR_TRY(available_actions, v.texts("available_actions"));
        return Part{ArtifactRef{transfer::move(artifact_id), transfer::move(kind),
                                transfer::move(file_name), transfer::move(summary),
                                transfer::move(status), transfer::move(available_actions)}};
    }
    if (kind == "reasoning") {
        IR_STATUS(v.fields({"kind", "text", "redacted"}));
        IR_TRY(value, v.text("text"));
        IR_TRY(redacted, v.boolean("redacted"));
        return Part{Reasoning{transfer::move(value), redacted}};
    }
    if (kind == "tool_call") {
        IR_STATUS(v.fields({"kind", "call_id", "name", "arguments"}));

        IR_TRY(call_id, v.id("call_id"));
        IR_TRY(name, v.id("name"));
        IR_TRY(arguments, v.take_object("arguments"));
        return Part{
            ToolCall{transfer::move(call_id), transfer::move(name), transfer::move(arguments)}};
    }
    if (kind == "tool_result") {
        IR_STATUS(v.fields({"kind", "call_id", "name", "content", "ok", "status", "structured",
                            "context_delivery", "replay_result_ref", "snapshot_refs"},
                           {"effect"}));

        IR_TRY(call_id, v.id("call_id"));
        IR_TRY(name, v.id("name"));
        IR_TRY(content, v.text("content"));
        IR_TRY(ok, v.boolean("ok"));
        IR_TRY(status, v.text("status"));
        IR_TRY(structured, v.optional_object("structured"));
        IR_TRY(context_delivery, v.optional_object("context_delivery"));
        IR_TRY(replay_result_ref, v.text("replay_result_ref"));
        std::vector<SnapshotRef> snapshots;
        std::optional<Effect> effect;
        auto* refs = v.field("snapshot_refs");
        IR_STATUS(array(refs));
        snapshots.reserve(refs->size());
        for (auto ref = refs->begin(); ref != refs->end(); ++ref) {
            IR_TRY(value, snapshot(std::exchange(*ref, {})));
            snapshots.push_back(transfer::move(value));
        }
        if (auto it_effect = v.source.find("effect");
            it_effect != v.source.end() && !it_effect->is_null()) {
            IR_TRY(parsed, parse_enum(&*it_effect, Effect_names));
            effect.emplace(parsed);
        }
        return Part{ToolResult{
            transfer::move(call_id), transfer::move(name), transfer::move(content), ok,
            transfer::move(status), transfer::move(structured), transfer::move(context_delivery),
            transfer::move(replay_result_ref), transfer::move(snapshots), effect}};
    }
    return Error{ErrorKind::schema, "unknown IR part kind"};
}
Json encode_tool_call(ToolCall const* call) {
    return {{"kind", "tool_call"},
            {"call_id", call->call_id},
            {"name", call->name},
            {"arguments", call->arguments}};
}
Json encode_part(Part const* p) {
    return transfer::inspect(p, [](auto const* v) -> Json {
        using T = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;
        if constexpr (std::is_same_v<T, Text>)
            return {{"kind", "text"}, {"text", v->text}};
        else if constexpr (std::is_same_v<T, Image>)
            return {
                {"kind", "image"}, {"source", v->source}, {"media_type", nullable(&v->media_type)}};
        else if constexpr (std::is_same_v<T, ArtifactRef>)
            return {{"kind", "artifact_ref"},
                    {"artifact_id", v->artifact_id},
                    {"artifact_kind", v->kind},
                    {"file_name", v->file_name},
                    {"summary", v->summary},
                    {"status", v->status},
                    {"available_actions", v->available_actions}};
        else if constexpr (std::is_same_v<T, Reasoning>)
            return {{"kind", "reasoning"}, {"text", v->text}, {"redacted", v->redacted}};
        else if constexpr (std::is_same_v<T, ToolCall>)
            return encode_tool_call(v);
        else {
            Json refs = Json::array();
            for (auto x = v->snapshot_refs.cbegin(); x != v->snapshot_refs.cend(); ++x)
                refs.push_back(encode_snapshot(&*x));
            Json out = {{"kind", "tool_result"},
                        {"call_id", v->call_id},
                        {"name", v->name},
                        {"content", v->content},
                        {"ok", v->ok},
                        {"status", v->status},
                        {"structured", nullable(&v->structured)},
                        {"context_delivery", nullable(&v->context_delivery)},
                        {"replay_result_ref", v->replay_result_ref},
                        {"snapshot_refs", transfer::move(refs)}};
            if (v->effect)
                Json(*name(*v->effect, Effect_names)).swap(out["effect"]);
            return out;
        }
    });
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
        IR_STATUS(m.read_optional_replay([](std::optional<Replay> const* stored) -> Status {
            auto* replay = &**stored;
            IR_STATUS(identifier(replay->shape.value));
            IR_STATUS(identifier(replay->endpoint_id));
            IR_STATUS(identifier(replay->model_id));
            IR_STATUS(object(&replay->payload));
            if (replay->source_payload)
                IR_STATUS(object(&*replay->source_payload));
            return {};
        }));
    }
    if (m.instruction_scope == Scope::next_user_message) {
        IR_REQUIRE((m.role == Role::system || m.role == Role::developer) && !m.parts.empty(),
                   "invalid turn-scoped instruction");
        for (auto p = m.parts.begin(); p != m.parts.end(); ++p)
            IR_REQUIRE(std::holds_alternative<Text>(*p), "invalid turn-scoped instruction");
    }
    for (auto p = m.parts.begin(); p != m.parts.end(); ++p) {
        IR_REQUIRE(!p->valueless_by_exception(), "invalid IR part");
        if (std::holds_alternative<Reasoning>(*p) || std::holds_alternative<ToolCall>(*p))
            IR_REQUIRE(m.role == Role::assistant, "assistant part on wrong role");
        else if (std::holds_alternative<ToolResult>(*p))
            IR_REQUIRE(m.role == Role::tool, "tool result on wrong role");
        else if (std::holds_alternative<ArtifactRef>(*p))
            IR_REQUIRE(m.role == Role::user, "artifact on wrong role");
        auto status = transfer::inspect(&*p, [](auto const* v) -> Status {
            using T = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;
            if constexpr (std::is_same_v<T, ArtifactRef>)
                IR_STATUS(identifier(v->artifact_id));
            else if constexpr (std::is_same_v<T, ToolCall>) {
                IR_STATUS(identifier(v->call_id));
                IR_STATUS(identifier(v->name));
                IR_STATUS(object(&v->arguments));
            } else if constexpr (std::is_same_v<T, ToolResult>) {
                IR_STATUS(identifier(v->call_id));
                IR_STATUS(identifier(v->name));
                if (v->structured)
                    IR_STATUS(object(&*v->structured));
                if (v->context_delivery)
                    IR_STATUS(object(&*v->context_delivery));
                if (v->effect)
                    IR_STATUS(valid_enum(*v->effect, Effect_names));
                for (auto ref = v->snapshot_refs.cbegin(); ref != v->snapshot_refs.cend(); ++ref)
                    IR_STATUS(identifier(ref->snapshot_id));
            }
            return {};
        });
        IR_STATUS(status);
    }
    return {};
}
std::optional<EffortUpdate> parse_effort_record(Json const* raw);
std::optional<EffortBindingIdentity> legacy_effort_binding(Json const* raw);
Status validate_message_record(MessageView m) {
    IR_REQUIRE(m.valid_owner_context(), "invalid owner context record");
    IR_REQUIRE(m.valid_owner_replay_controls(), "invalid owner replay control record");
    IR_REQUIRE(m.valid_owner_commitments(), "invalid owner commitment record");
    IR_REQUIRE(m.valid_owner_diagnostics(), "invalid provider diagnostic record");
    IR_REQUIRE(m.valid_owner_summary(), "invalid owner text summary record");
    IR_REQUIRE(m.valid_owner_prompt_provenance(), "invalid owner prompt provenance record");
    IR_REQUIRE(m.valid_legacy_effort_spelling([](EffortEvent const* event, Json const* raw) {
        auto decoded = parse_effort_record(raw);
        if (auto* typed = std::get_if<EffortUpdate>(event))
            return decoded && *decoded == *typed;
        auto* malformed = std::get_if<MalformedEffortUpdate>(event);
        return malformed && !decoded && malformed->historical_binding == legacy_effort_binding(raw);
    }),
               "legacy effort spelling differs from its semantic event");
    IR_REQUIRE(m.valid_legacy_continuity_spelling(),
               "legacy continuity spelling differs from its cache boundary");
    return validate_message(m);
}
Result<Policy> decode_policy(Json document, std::optional<ResolvedPolicy> resolved = {}) {
    RecordReader v{transfer::move(document)};
    Policy p;
    if (resolved) {
        IR_STATUS(v.fields({"temperature", "tool_choice"}));
        p.max_output_tokens = resolved->max_output_tokens;
        if (resolved->thinking_level)
            p.thinking_level.emplace(*resolved->thinking_level);
        if (resolved->thinking_budget_tokens)
            p.thinking_budget_tokens.emplace(*resolved->thinking_budget_tokens);
        p.thinking_selection = resolved->thinking_selection;
        if (resolved->reasoning_context)
            p.reasoning_context.emplace(*resolved->reasoning_context);
        if (auto* temp = v.field("temperature"); !temp->is_null()) {
            IR_REQUIRE(temp->is_number(), "invalid temperature");
            p.temperature.emplace(temp->get<double>());
            IR_REQUIRE(std::isfinite(*p.temperature), "nonfinite temperature");
        }
        {
            IR_TRY(tool_choice, v.text("tool_choice"));
            p.tool_choice.assign(transfer::move(tool_choice));
        }
        return p;
    }
    IR_STATUS(
        v.fields({"max_output_tokens", "temperature", "thinking_level", "thinking_budget_tokens",
                  "tool_choice", "thinking_selection", "reasoning_context"}));
    {
        IR_TRY(max_output_tokens, v.natural("max_output_tokens", true));
        p.max_output_tokens = max_output_tokens;
    }
    if (auto* temp = v.field("temperature"); !temp->is_null()) {
        IR_REQUIRE(temp->is_number(), "invalid temperature");
        p.temperature.emplace(temp->get<double>());
        IR_REQUIRE(std::isfinite(*p.temperature), "nonfinite temperature");
    }
    auto* thinking = v.field("thinking_level");
    if (!thinking->is_null()) {
        IR_TRY(thinking_level, parse_enum(thinking, Thinking_names));
        p.thinking_level.emplace(thinking_level);
    }
    auto* budget = v.field("thinking_budget_tokens");
    if (!budget->is_null()) {
        IR_TRY(n, natural_value(budget));
        IR_REQUIRE(n > 0, "invalid thinking budget");
        p.thinking_budget_tokens.emplace(n);
    }
    {
        IR_TRY(tool_choice, v.text("tool_choice"));
        p.tool_choice.assign(transfer::move(tool_choice));
    }
    {
        IR_TRY(thinking_selection,
               parse_enum(v.field("thinking_selection"), ThinkingSelection_names));
        p.thinking_selection = thinking_selection;
    }
    auto* reasoning = v.field("reasoning_context");
    if (!reasoning->is_null()) {
        IR_TRY(reasoning_context, parse_enum(reasoning, ReasoningContext_names));
        p.reasoning_context.emplace(reasoning_context);
    }
    return p;
}
Status validate_policy(Policy const* p) {
    IR_REQUIRE(p->max_output_tokens > 0, "nonpositive output bound");
    IR_REQUIRE(!p->temperature || std::isfinite(*p->temperature), "nonfinite temperature");
    IR_REQUIRE(!p->thinking_budget_tokens || *p->thinking_budget_tokens > 0,
               "nonpositive thinking bound");
    if (p->thinking_level)
        IR_STATUS(valid_enum(*p->thinking_level, Thinking_names));
    IR_STATUS(valid_enum(p->thinking_selection, ThinkingSelection_names));
    if (p->reasoning_context)
        IR_STATUS(valid_enum(*p->reasoning_context, ReasoningContext_names));
    return {};
}
Json encode_policy(Policy const* p) {
    return {{"max_output_tokens", p->max_output_tokens},
            {"temperature", nullable(&p->temperature)},
            {"thinking_level",
             p->thinking_level ? Json(*name(*p->thinking_level, Thinking_names)) : Json(nullptr)},
            {"thinking_budget_tokens", nullable(&p->thinking_budget_tokens)},
            {"tool_choice", p->tool_choice},
            {"thinking_selection", *name(p->thinking_selection, ThinkingSelection_names)},
            {"reasoning_context", p->reasoning_context
                                      ? Json(*name(*p->reasoning_context, ReasoningContext_names))
                                      : Json(nullptr)}};
}
} // namespace
Status scan_json(std::string_view input, lease::access::exclusive_access<JsonTokenSink> sink) {
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    // The scalar text lexer treats raw NUL as end of input. Refuse a truncated
    // prefix before scanning, including for schema-specific consumers.
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    ScalarLexer lexer(transfer::move(sink));
    if (!Json::sax_parse(input.begin(), input.end(), &lexer))
        return lexer.error().value_or(Error{ErrorKind::syntax, "invalid canonical IR JSON"});
    return lexer.error();
}

Result<Json> parse_json(std::string_view input, JsonScanMode mode) {
    Builder builder;
    if (auto error = scan_json(input, builder.writer(), mode))
        return *error;
    if (!builder.have_root || !builder.stack.empty())
        return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
    return transfer::move(builder).root;
}
Result<Json> parse_json(std::string_view input) {
    return parse_json(input, JsonScanMode::automatic);
}
Result<SnapshotRef> decode_snapshot_reference(Json v) {
    if (!v.is_object())
        return Error{ErrorKind::schema, "snapshot reference object required"};
    if (!v.contains("origin_call_id"))
        Json("").swap(v["origin_call_id"]);
    if (!v.contains("coverage"))
        Json("unknown").swap(v["coverage"]);
    return snapshot(transfer::move(v));
}
Result<ToolResult> decode_tool_result(Json v) {
    auto result = decode_part(transfer::move(v));
    if (std::holds_alternative<Error>(result))
        return std::get<Error>(transfer::move(result));
    if (!std::holds_alternative<ToolResult>(std::get<Part>(result)))
        return Error{ErrorKind::schema, "tool result part required"};
    return std::get<ToolResult>(std::get<Part>(transfer::move(result)));
}
// The old public envelope has a 128 MiB ASCII JSON limit, 2M nodes and
// depth 128. Keep those admission bounds for the typed input without writing
// an envelope merely to measure it. Count the exact Python canonical spelling
// of scalar strings; open objects already arrived in that spelling.
namespace {
struct AuthoredResultReader {
    static constexpr std::size_t byte_limit = 128 * 1024 * 1024, node_limit = 2'000'000;
    AuthoredToolResult input;
    std::size_t bytes = 0, nodes = 0;
    Status debit(std::size_t count) {
        if (count > byte_limit - bytes)
            return Error{ErrorKind::limit, "IR JSON byte limit"};
        bytes += count;
        return {};
    }
    // For ordinary tool results the conservative bound proves admission
    // without scanning the scalar output again just to count JSON escapes.
    // The exact (allocation-free) calculation is only needed near the limit.
    std::size_t extra_upper = 0;
    Status scalar(std::string_view value) {
        IR_STATUS(debit(value.size()));
        if (!valid_utf8(value))
            return Error{ErrorKind::schema, "invalid authored tool result UTF-8"};
        extra_upper += std::min(byte_limit - extra_upper, value.size() * 5);
        return {};
    }
    Status measure_extra(std::string_view value) {
        std::size_t escaped = 0;
        // Valid UTF-8: a continuation byte contributes nothing beyond its lead.
        for (char raw_byte : value) {
            auto c = static_cast<unsigned char>(raw_byte);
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
    }
    Status open(std::optional<std::string> const* payload, std::optional<Json>* destination) {
        if (!*payload)
            return {};
        Builder builder;
        builder.nodes = nodes;
        builder.depth_offset = 1;
        if (auto error = scan_json(**payload, builder.writer(), JsonScanMode::automatic))
            return error;
        if (!builder.have_root || !builder.stack.empty())
            return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
        IR_REQUIRE(builder.root.is_object(), "expected IR object");
        nodes = builder.nodes;
        destination->emplace(transfer::move(builder).root);
        return {};
    }
    Status validate() {
        auto* result = &input.value;
        IR_REQUIRE(!result->structured && !result->context_delivery,
                   "authored object must use its open field");
        IR_STATUS(identifier(result->call_id));
        IR_STATUS(identifier(result->name));
        IR_REQUIRE(!result->status.empty(), "empty authored tool result status");

        constexpr std::string_view shell =
            R"json({"kind":"tool_result","call_id":"","name":"","content":"","ok":true,"status":"","structured":null,"context_delivery":null,"replay_result_ref":"","snapshot_refs":[]})json";
        constexpr std::string_view ref_shell =
            R"json({"snapshot_id":"","path":"","digest":"","size_bytes":0,"origin_call_id":"","coverage":""})json";
        bytes = shell.size() + !result->ok -
                4 * (bool(input.structured_json) + bool(input.context_delivery_json));
        // Root plus ten children; the two open values replace their null nodes.
        nodes = 11 + bool(result->effect) - bool(input.structured_json) -
                bool(input.context_delivery_json);
        const std::array<std::string_view, 5> fields{result->call_id, result->name, result->content,
                                                     result->status, result->replay_result_ref};
        for (std::size_t i = 0; i < fields.size(); ++i)
            IR_STATUS(scalar(fields[i]));
        if (result->effect) {
            auto spelling = name(*result->effect, Effect_names);
            IR_REQUIRE(spelling, "invalid IR enum value");
            IR_STATUS(debit(std::string_view(R"json(,"effect":"")json").size() + spelling->size()));
        }
        if (result->snapshot_refs.size() > (node_limit - nodes) / 7)
            return Error{ErrorKind::limit, "IR JSON node limit"};
        nodes += result->snapshot_refs.size() * 7;
        bool first = true;
        for (auto ref = result->snapshot_refs.cbegin(); ref != result->snapshot_refs.cend();
             ++ref) {
            IR_STATUS(identifier(ref->snapshot_id));
            IR_STATUS(debit(ref_shell.size() + !first));
            first = false;
            for (auto n = ref->size_bytes; n >= 10; n /= 10)
                IR_STATUS(debit(1));
            IR_STATUS(scalar(ref->snapshot_id));
            IR_STATUS(scalar(ref->path));
            IR_STATUS(scalar(ref->digest));
            IR_STATUS(scalar(ref->origin_call_id));
            IR_STATUS(scalar(ref->coverage));
        }
        if (input.structured_json)
            IR_STATUS(debit(input.structured_json->size()));
        if (input.context_delivery_json)
            IR_STATUS(debit(input.context_delivery_json->size()));
        if (extra_upper > byte_limit - bytes) {
            for (std::size_t i = 0; i < fields.size(); ++i)
                IR_STATUS(measure_extra(fields[i]));
            for (auto ref = result->snapshot_refs.cbegin(); ref != result->snapshot_refs.cend();
                 ++ref) {
                IR_STATUS(measure_extra(ref->snapshot_id));
                IR_STATUS(measure_extra(ref->path));
                IR_STATUS(measure_extra(ref->digest));
                IR_STATUS(measure_extra(ref->origin_call_id));
                IR_STATUS(measure_extra(ref->coverage));
            }
        }
        IR_STATUS(open(&input.structured_json, &result->structured));
        IR_STATUS(open(&input.context_delivery_json, &result->context_delivery));
        return {};
    }
};
}
Result<ToolResult> decode_authored_tool_result(AuthoredToolResult input) {
    AuthoredResultReader reader{transfer::move(input)};
    IR_STATUS(reader.validate());
    return transfer::move(reader).input.value;
}
namespace {
std::optional<EffortUpdate> parse_effort_record(Json const* raw) {
    if (!raw->is_object())
        return {};
    auto string = [raw](char const* key) -> std::string const* {
        auto it = raw->find(key);
        return it == raw->end() ? nullptr : it->get_ptr<std::string const*>();
    };
    auto endpoint = string("endpoint_id"), model = string("model_id"), shape = string("wire_shape"),
         effort = string("effort");
    auto origin = raw->find("route_origin");
    if (!endpoint || !model || !shape || !effort || endpoint->empty() || model->empty() ||
        shape->empty() || effort->empty() ||
        (origin != raw->end() && !origin->is_null() && !origin->is_string()))
        return {};
    return EffortUpdate{*endpoint, *model, *shape, *effort,
                        origin != raw->end() && origin->is_string() ? origin->get<std::string>()
                                                                    : std::string{}};
}
std::optional<EffortBindingIdentity> legacy_effort_binding(Json const* raw) {
    if (!raw->is_object())
        return {};
    auto string = [raw](char const* key) -> std::string const* {
        auto it = raw->find(key);
        return it == raw->end() ? nullptr : it->get_ptr<std::string const*>();
    };
    auto endpoint = string("endpoint_id"), model = string("model_id"), shape = string("wire_shape");
    if (!endpoint || !model || !shape)
        return {};
    std::string route_origin;
    if (auto origin = raw->find("route_origin"); origin != raw->end() && !origin->is_null()) {
        if (origin->is_string())
            route_origin.assign(origin->get<std::string>());
        else if (origin->is_boolean()  ? origin->get<bool>()
                 : origin->is_number() ? origin->get<double>() != 0
                                       : !origin->empty())
            return {};
    }
    return EffortBindingIdentity{*endpoint, *model, *shape, transfer::move(route_origin)};
}
Status import_provider_commitments(Message* message) {
    if (message->role != Role::assistant || authored_tool_context(message))
        return {};
    auto item = message->metadata.find("committed_items");
    if (item == message->metadata.end())
        return {};
    IR_REQUIRE(std::holds_alternative<std::monostate>(message->owner.committed_items),
               "duplicate commitment record");
    Json raw = std::exchange(*item, {});
    message->metadata.erase(item);
    auto parse = [](Json const* raw) -> std::optional<ProviderItemReceipts> {
        if (!raw->is_array())
            return {};
        ProviderItemReceipts out;
        std::set<std::string_view> ids;
        out.reserve(raw->size());
        for (auto row = raw->begin(); row != raw->end(); ++row) {
            if (!row->is_object() || row->size() != 2 || !row->contains("item_id") ||
                !row->contains("item_kind") || !(*row)["item_id"].is_string() ||
                !(*row)["item_kind"].is_string())
                return {};
            auto* id = (*row)["item_id"].get_ptr<std::string const*>();
            if (id->empty() || !ids.insert(*id).second)
                return {};
            auto kind = (*row)["item_kind"].get<std::string>();
            std::optional<AssistantItemKind> typed;
            for (auto choice : {AssistantItemKind::message, AssistantItemKind::reasoning,
                                AssistantItemKind::tool_call, AssistantItemKind::unknown})
                if (kind == receipt_kind(choice))
                    typed.emplace(choice);
            if (!typed)
                return {};
            out.push_back({*id, *typed});
        }
        return out;
    };
    if (auto typed = parse(&raw))
        message->owner.committed_items.emplace<ProviderItemReceipts>(*transfer::move(typed));
    else
        message->owner.committed_items.emplace<Json>(transfer::move(raw));
    return {};
}
Status import_replay_controls(Message* message) {
    if (authored_tool_context(message))
        return {};
    if (auto found = message->metadata.find("preserve_replay_for_output_recovery");
        found != message->metadata.end()) {
        IR_REQUIRE(message->controls.recovery_replay == RecoveryReplay::none &&
                       !message->owner.legacy_recovery_replay,
                   "duplicate recovery replay control");
        auto raw = std::exchange(*found, {});
        message->metadata.erase(found);
        if (raw.is_boolean() && raw.get<bool>())
            message->controls.recovery_replay = RecoveryReplay::preserve;
        else {
            message->controls.recovery_replay = RecoveryReplay::malformed;
            message->owner.legacy_recovery_replay.emplace(transfer::move(raw));
        }
    }
    if (message->role == Role::assistant) {
        if (auto found = message->metadata.find("protocol_tool_inventory_adapted");
            found != message->metadata.end()) {
            IR_REQUIRE(std::holds_alternative<std::monostate>(message->owner.protocol_adaptation),
                       "duplicate protocol adaptation record");
            auto raw = std::exchange(*found, {});
            message->metadata.erase(found);
            if (raw.is_boolean())
                message->owner.protocol_adaptation.emplace<bool>(raw.get<bool>());
            else
                message->owner.protocol_adaptation.emplace<Json>(transfer::move(raw));
        }
    }
    return {};
}
Status import_legacy_model_controls(Message* message) {
    if (authored_tool_context(message))
        return {};
    if (auto boundary = message->metadata.find("continuity_part_index");
        boundary != message->metadata.end()) {
        IR_REQUIRE(message->controls.cache_boundary == CacheBoundary::none &&
                       !message->owner.legacy_continuity_record,
                   "duplicate cache boundary record");
        auto raw = std::exchange(*boundary, {});
        message->metadata.erase(boundary);
        auto starts = legacy_continuity_starts(&raw);
        if (starts)
            message->controls.cache_boundary = CacheBoundary::continuity_start;
        if (!starts || !raw.is_number_integer())
            message->owner.legacy_continuity_record.emplace(transfer::move(raw));
    }
    auto marker = message->metadata.find("pal_effort_update");
    if (marker == message->metadata.end())
        return {};
    IR_REQUIRE(!message->controls.has_effort(), "duplicate effort control record");
    auto raw = std::exchange(*marker, {});
    message->metadata.erase(marker);
    if (auto typed = parse_effort_record(&raw)) {
        bool preserve = raw != effort_record(&*typed);
        message->controls.effort.emplace<EffortUpdate>(*transfer::move(typed));
        if (preserve)
            message->owner.legacy_effort_record.emplace(transfer::move(raw));
    } else {
        // Preserve old data for inspection/compaction; the model receives a
        // typed malformed state, never an invented or silently absent update.
        message->controls.effort.emplace<MalformedEffortUpdate>(legacy_effort_binding(&raw));
        message->owner.legacy_effort_record.emplace(transfer::move(raw));
    }
    return {};
}
}
Status Message::import_record() {
    IR_STATUS(import_conversation_record());
    IR_STATUS(import_legacy_model_controls(this));
    IR_STATUS(import_provider_commitments(this));
    IR_STATUS(import_replay_controls(this));
    IR_STATUS(validate_message_record(MessageView(lease::access::make_ro(std::as_const(*this)))));
    return {};
}
Result<Message> decode_message(Json document) {
    RecordReader v{transfer::move(document)};
    IR_STATUS(v.fields({"role", "parts", "message_id", "state", "semantic_kind", "prompt_region",
                        "replay", "metadata"},
                       {"instruction_scope"}));
    Message m;
    {
        IR_TRY(role, parse_enum(v.field("role"), Role_names));
        m.role = role;
    }
    {
        IR_TRY(message_id, v.id("message_id"));
        m.message_id.assign(transfer::move(message_id));
    }
    {
        IR_TRY(state, parse_enum(v.field("state"), State_names));
        m.state = state;
    }
    {
        IR_TRY(semantic_kind, v.text("semantic_kind"));
        m.semantic_kind.assign(transfer::move(semantic_kind));
    }
    {
        IR_TRY(prompt_region, parse_enum(v.field("prompt_region"), Region_names));
        m.prompt_region = prompt_region;
    }
    auto* parts = v.field("parts");
    IR_STATUS(array(parts));
    m.parts.reserve(parts->size());
    for (auto p = parts->begin(); p != parts->end(); ++p) {
        IR_TRY(value, decode_part(std::exchange(*p, {})));
        m.parts.push_back(transfer::move(value));
    }
    if (RecordReader r{v.take("replay")}; !r.source.is_null()) {
        IR_STATUS(r.fields({"wire_shape", "endpoint_id", "model_id", "payload", "source_payload"}));
        IR_TRY(shape, r.id("wire_shape"));
        IR_TRY(endpoint, r.id("endpoint_id"));
        IR_TRY(model, r.id("model_id"));
        IR_TRY(payload, r.take_object("payload"));
        IR_TRY(source, r.optional_object("source_payload"));
        m.replay.emplace(Replay{ShapeId{transfer::move(shape)}, transfer::move(endpoint),
                                transfer::move(model), transfer::move(payload),
                                transfer::move(source)});
    }
    IR_TRY(metadata, v.take_object("metadata"));
    m.metadata.swap(metadata);
    // Explicit import of the old response diagnostic satellite. It is
    // never interpreted as provider request information.
    if (m.role == Role::assistant) {
        auto diagnostics = m.metadata.find("provider_response_metadata");
        if (diagnostics != m.metadata.end()) {
            IR_STATUS(object(&*diagnostics));
            m.owner.provider_diagnostics.emplace(std::exchange(*diagnostics, {}));
            m.metadata.erase(diagnostics);
        }
    }
    if (auto it = v.source.find("instruction_scope"); it != v.source.end()) {
        IR_TRY(instruction_scope, parse_enum(&*it, Scope_names));
        m.instruction_scope = instruction_scope;
    }
    IR_STATUS(m.import_record());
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
        for (auto it = m.parts.begin(); it != m.parts.end(); ++it)
            parts.push_back(encode_part(&*it));
    Json replay = nullptr;
    if (replay_encoding == ReplayEncoding::full && m.replay)
        m.read_optional_replay([](std::optional<Replay> const* stored) -> Json {
             auto* value = &**stored;
             return {{"wire_shape", value->shape.value},
                     {"endpoint_id", value->endpoint_id},
                     {"model_id", value->model_id},
                     {"payload", value->payload},
                     {"source_payload", nullable(&value->source_payload)}};
         }).swap(replay);
    Json v = {{"role", *name(m.role, Role_names)},
              {"parts", transfer::move(parts)},
              {"message_id", m.message_id},
              {"state", *name(m.state, State_names)},
              {"semantic_kind", m.semantic_kind},
              {"prompt_region", *name(m.prompt_region, Region_names)},
              {"replay", transfer::move(replay)},
              {"metadata", nullptr}};
    Json(owner_encoding == OwnerEncoding::record ? m.legacy_owner_fields() : m.semantic_fields())
        .swap(v["metadata"]);
    if (m.instruction_scope != Scope::persistent)
        Json(*name(m.instruction_scope, Scope_names)).swap(v["instruction_scope"]);
    return v;
}
}
Result<Json> encode_message(Message const* m) {
    return encode_message(MessageView(lease::access::make_ro(std::as_const(*m))));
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
Status ToolCall::check_arguments() const {
    return validate_wire_json(&arguments);
}
Result<AssistantDeltaRef> NativeValues::seal_assistant_delta(AssistantDelta delta) {
    return std::visit(
        [](auto member) -> Result<AssistantDeltaRef> {
            auto const* value = &member;
            using T = std::remove_cv_t<std::remove_pointer_t<decltype(value)>>;
            if constexpr (std::is_same_v<T, Text> || std::is_same_v<T, Reasoning>) {
                IR_REQUIRE(valid_utf8(value->text), "invalid assistant delta UTF-8");
            } else if constexpr (std::is_same_v<T, ToolCall>) {
                IR_STATUS(identifier(value->call_id));
                IR_STATUS(identifier(value->name));
                IR_REQUIRE(valid_utf8(value->call_id) && valid_utf8(value->name),
                           "invalid assistant call identity UTF-8");
                IR_REQUIRE(value->arguments.is_object(), "expected IR object");
                IR_STATUS(member.check_arguments());
            } else if constexpr (std::is_same_v<T, AssistantItemCommit>) {
                IR_STATUS(identifier(value->item_id));
                IR_REQUIRE(valid_utf8(value->item_id), "invalid assistant item identity UTF-8");
                IR_REQUIRE(value->kind == AssistantItemKind::message ||
                               value->kind == AssistantItemKind::reasoning ||
                               value->kind == AssistantItemKind::tool_call ||
                               value->kind == AssistantItemKind::unknown,
                           "invalid assistant item kind");
                IR_REQUIRE((value->kind == AssistantItemKind::tool_call) ==
                               bool(value->tool_call_id),
                           "invalid assistant commitment call identity");
                if (value->tool_call_id) {
                    IR_STATUS(identifier(*value->tool_call_id));
                    IR_REQUIRE(valid_utf8(*value->tool_call_id),
                               "invalid assistant commitment identity UTF-8");
                }
            }
            return AssistantDeltaRef(std::in_place, AssistantDelta{transfer::move(member)});
        },
        transfer::move(delta));
}
Result<AssistantPreviewRef> NativeValues::append_assistant_preview(AssistantPreviewRef previous,
                                                                   AssistantDeltaRef delta) {
    if (!delta)
        return Error{ErrorKind::schema, "missing assistant delta"};
    AssistantPreview value = previous ? *previous.get() : AssistantPreview{};
    if (value.sequence == std::numeric_limits<std::uint64_t>::max() ||
        value.part_count == std::numeric_limits<std::size_t>::max())
        return Error{ErrorKind::limit, "assistant preview exhausted"};
    ++value.sequence;
    transfer::inspect(delta.get(), [preview = &value](auto const* item) {
        using T = std::remove_cv_t<std::remove_pointer_t<decltype(item)>>;
        if constexpr (std::is_same_v<T, Text>) {
            if (preview->last != PreviewPartKind::text)
                ++preview->part_count;
            preview->last = PreviewPartKind::text;
        } else if constexpr (std::is_same_v<T, Reasoning>) {
            if (preview->last != PreviewPartKind::reasoning ||
                preview->last_redacted != item->redacted)
                ++preview->part_count;
            preview->last = PreviewPartKind::reasoning;
            preview->last_redacted = item->redacted;
        } else if constexpr (std::is_same_v<T, ToolCall>) {
            ++preview->part_count;
            preview->last = PreviewPartKind::tool;
            preview->has_tool_calls = true;
        }
    });
    std::optional<Ref<AssistantPreviewNode>> node(Ref<AssistantPreviewNode>(
        std::in_place, AssistantPreviewNode{1, transfer::move(delta), {}, {}}));
    while (!value.roots.empty() && value.roots.back()->count == (*node)->count) {
        if ((*node)->count > std::numeric_limits<std::size_t>::max() / 2)
            return Error{ErrorKind::limit, "assistant preview extent exhausted"};
        auto left = std::exchange(value.roots.back(), {});
        value.roots.pop_back();
        auto size = (*node)->count * 2;
        auto right = std::exchange(*node, {});
        node.emplace(Ref<AssistantPreviewNode>(
            std::in_place,
            AssistantPreviewNode{size, {}, transfer::move(left), transfer::move(right)}));
    }
    value.roots.push_back(*transfer::move(node));
    return AssistantPreviewRef(std::in_place, transfer::move(value));
}

Result<Json> encode_assistant_preview_parts(AssistantPreviewRef preview) {
    if (!preview)
        return Error{ErrorKind::schema, "missing assistant preview"};
    Message message;
    message.role = Role::assistant;
    message.message_id.assign("preview");
    message.state = State::in_progress;
    message.parts.reserve(preview->part_count);
    // Local immutable tree traversal; no reference escapes the pinned value.
    for (auto root : preview->roots) {
        std::vector<Ref<AssistantPreviewNode>> stack{root};
        while (!stack.empty()) {
            auto node = std::exchange(stack.back(), {});
            stack.pop_back();
            if (!node->delta) {
                if (!node->left || !node->right)
                    return Error{ErrorKind::schema, "invalid assistant preview tree"};
                stack.push_back(node->right);
                stack.push_back(node->left);
                continue;
            }
            transfer::inspect(node->delta.get(), [output = &message](auto const* value) {
                using T = std::remove_cv_t<std::remove_pointer_t<decltype(value)>>;
                if constexpr (std::is_same_v<T, Text>) {
                    if (!output->parts.empty())
                        if (auto* prior = std::get_if<Text>(&output->parts.back())) {
                            prior->text.append(value->text);
                            return;
                        }
                    output->parts.emplace_back(*value);
                } else if constexpr (std::is_same_v<T, Reasoning>) {
                    if (!output->parts.empty())
                        if (auto* prior = std::get_if<Reasoning>(&output->parts.back());
                            prior && prior->redacted == value->redacted) {
                            prior->text.append(value->text);
                            return;
                        }
                    output->parts.emplace_back(*value);
                } else if constexpr (std::is_same_v<T, ToolCall>)
                    output->parts.emplace_back(*value);
            });
        }
    }
    if (message.parts.size() != preview->part_count)
        return Error{ErrorKind::schema, "assistant preview extent changed"};
    IR_TRY(encoded, encode_message(MessageView(lease::access::make_ro(std::as_const(message)))));
    return std::exchange(encoded.at("parts"), {});
}
// Compatibility reader: walk only when the consumer asks for the commit list.
Result<Json> encode_assistant_preview_commits(AssistantPreviewRef preview) {
    if (!preview)
        return Error{ErrorKind::schema, "missing assistant preview"};
    Json items = Json::array();
    for (auto root : preview->roots) {
        std::vector<Ref<AssistantPreviewNode>> stack{root};
        while (!stack.empty()) {
            auto node = std::exchange(stack.back(), {});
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
            if (auto* item = std::get_if<AssistantItemCommit>(node->delta.get())) {
                auto kind = receipt_kind(item->kind);
                if (kind.empty())
                    return Error{ErrorKind::schema, "invalid assistant commitment kind"};
                items.push_back({{"item_id", item->item_id}, {"item_kind", kind}});
            }
        }
    }
    return items;
}
Result<MessageBatch> NativeValues::seal_messages(std::vector<Message> values) {
    for (std::size_t i = 0; i < values.size(); ++i)
        IR_STATUS(values[i].import_record());
    return MessageBatch(transfer::move(values));
}
Result<MessageBatch> decode_messages(Json v, std::size_t hint) {
    IR_REQUIRE(v.is_array(), "expected IR array");
    std::vector<Message> batch;
    batch.reserve(std::max(v.size(), std::min<std::size_t>(hint, 65536)));
    for (auto it = v.begin(); it != v.end(); ++it) {
        IR_TRY(value, decode_message(std::exchange(*it, {})));
        batch.push_back(transfer::move(value));
    }
    return NativeValues::seal_messages(transfer::move(batch));
}
Result<Json> encode_messages(MessageBatch const batch) {
    IR_REQUIRE(bool(batch), "missing message batch");
    Json out = Json::array();
    out.get_ptr<Json::array_t*>()->reserve(batch->size());
    for (auto m : MessageRange(batch)) {
        IR_TRY(value, encode_message(m));
        out.push_back(transfer::move(value));
    }
    return out;
}
Result<ActiveInput> NativeValues::seal_active_input(std::vector<MessageSlice> slices) {
    for (auto slice : slices) {
        IR_REQUIRE(bool(slice), "missing active input range");
        for (auto message : slice.view().messages())
            IR_REQUIRE(message.state == State::complete, "active input requires complete messages");
    }
    IR_TRY(value, seal_input(transfer::move(slices)));
    return ActiveInput(transfer::move(value));
}
Result<ActiveInput> NativeValues::as_active_input(FrozenInput input) {
    IR_REQUIRE(bool(input), "missing active input pin");
    for (auto slice : input->slices())
        for (auto message : slice.messages())
            IR_REQUIRE(message.state == State::complete, "active input requires complete messages");
    return ActiveInput(transfer::move(input));
}
Result<ActiveInput> NativeValues::join_active_input(ActiveInput left, ActiveInput right) {
    if (!left || !right)
        return Error{ErrorKind::schema, "missing active input join"};
    auto combined = append_active(left.pin(), right);
    if (std::holds_alternative<Error>(combined))
        return std::get<Error>(transfer::move(combined));
    // Both operands already carry the complete-message seal. Rechecking
    // every previously admitted active range would defeat incremental R.
    return ActiveInput(std::get<FrozenInput>(transfer::move(combined)));
}
Result<FrozenInput> NativeValues::append_active(FrozenInput const prefix,
                                                ActiveInput const active) {
    IR_REQUIRE(prefix && active, "missing native active input");
    if (active->count > std::numeric_limits<std::size_t>::max() - prefix->count)
        return Error{ErrorKind::limit, "frozen active input size overflow"};
    if (!active->count)
        return prefix;
    auto ranges = *prefix->inventory_.get();
    for (std::size_t i = 0; i < active->inventory_->size(); ++i) {
        auto range = (*active->inventory_.get())[i];
        ranges.push_back(range.subrange(0, range.count_, {}, active->selection_));
    }
    auto inventory = MessageSlices::Inventory(std::in_place, transfer::move(ranges));
    return FrozenInput(std::in_place,
                       MessageSlices{transfer::move(inventory), prefix->count + active->count,
                                     prefix->selection_});
}
Result<FrozenInput> NativeValues::seal_input(std::vector<MessageSlice> slices) {
    std::size_t count = 0;
    for (auto slice : slices) {
        IR_REQUIRE(bool(slice), "missing frozen input range");
        auto messages = slice.view().messages();
        if (messages.size() > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "frozen input size overflow"};
        for (auto message : messages)
            for (auto it = message.parts.begin(); it != message.parts.end(); ++it)
                IR_REQUIRE(!std::holds_alternative<ArtifactRef>(*it),
                           "unresolved artifact at request boundary");
        count += messages.size();
    }
    auto inventory = MessageSlices::Inventory(std::in_place, transfer::move(slices));
    return FrozenInput(std::in_place,
                       MessageSlices{transfer::move(inventory), count, MetadataSelection::all});
}
// Compose checked subranges of immutable owner pins. No Message or text
// is copied; a range can carry its own model-metadata and region overlay.
Result<FrozenInput> NativeValues::compose_input(std::vector<InputRange> selected) {
    std::vector<MessageSlice> ranges;
    ranges.reserve(selected.size());
    std::size_t count = 0;
    for (std::size_t i = 0; i < selected.size(); ++i) {
        auto item = std::exchange(selected[i], {});
        if (item.count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "composed input size overflow"};
        if (std::holds_alternative<MessageBatch>(item.source)) {
            IR_TRY(range, MessageSlice::select(std::get<MessageBatch>(item.source), item.first,
                                               item.count));
            auto view = range.view().messages();
            for (auto message : view)
                for (auto it = message.parts.begin(); it != message.parts.end(); ++it)
                    IR_REQUIRE(!std::holds_alternative<ArtifactRef>(*it),
                               "unresolved artifact at request boundary");
            if (item.count)
                ranges.push_back(
                    range.subrange(0, item.count, item.region, MetadataSelection::all));
        } else {
            auto pin = std::get<FrozenInput>(item.source);
            IR_REQUIRE(pin && item.first <= pin->count && item.count <= pin->count - item.first,
                       "invalid composed input range");
            auto skip = item.first, left = item.count;
            for (std::size_t j = 0; j < pin->inventory_->size(); ++j) {
                auto range = (*pin->inventory_.get())[j];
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
    auto inventory = MessageSlices::Inventory(std::in_place, transfer::move(ranges));
    return FrozenInput(std::in_place,
                       MessageSlices{transfer::move(inventory), count, MetadataSelection::all});
}
// Splice one sealed batch into a logical input. Only its own parts need
// admission. The original immutable inventory was checked by seal_input.
Result<FrozenInput> NativeValues::insert_input(FrozenInput const source, std::size_t position,
                                               MessageBatch addition) {
    IR_REQUIRE(source && source->selection_ == MetadataSelection::all,
               "invalid frozen insertion position");
    return splice_input(source, position, transfer::move(addition));
}
Result<FrozenInput> NativeValues::splice_input(FrozenInput const source, std::size_t position,
                                               MessageBatch addition) {
    IR_REQUIRE(source && position <= source->count, "invalid frozen insertion position");
    IR_REQUIRE(addition && !addition->empty(), "missing inserted messages");
    if (addition->size() > std::numeric_limits<std::size_t>::max() - source->count)
        return Error{ErrorKind::limit, "frozen input size overflow"};
    for (auto message : MessageRange(addition))
        for (auto it = message.parts.begin(); it != message.parts.end(); ++it)
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(*it),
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
    auto inventory = MessageSlices::Inventory(std::in_place, transfer::move(ranges));
    return FrozenInput(std::in_place,
                       MessageSlices{transfer::move(inventory), source->count + addition->size(),
                                     source->selection_});
}
Result<FrozenInput> NativeValues::model_input(FrozenInput const source) {
    IR_REQUIRE(bool(source), "missing frozen model input");
    if (source->selection_ == MetadataSelection::model)
        return source;
    return FrozenInput(std::in_place,
                       MessageSlices{source->inventory_, source->count, MetadataSelection::model});
}
Result<FrozenLeftRef> NativeValues::seal_left(LeftStamp stamp, MessageBatch segment,
                                              FrozenLeftRef parent) {
    IR_STATUS(identifier(stamp.incarnation));
    IR_STATUS(identifier(stamp.cut_id));
    IR_REQUIRE(bool(segment), "missing frozen segment");
    std::size_t count = segment->size(), depth = 1;
    if (parent) {
        IR_REQUIRE(!segment->empty(), "empty left promotion");
        IR_REQUIRE(parent->permits(&stamp), "stale left promotion");
        if (parent->depth() >= 4096 ||
            count > std::numeric_limits<std::size_t>::max() - parent->message_count())
            return Error{ErrorKind::limit, "frozen left bound"};
        count += parent->message_count();
        depth += parent->depth();
    }
    // The owner must already hold the L1 cut authority; this checks the
    // closed effective-message contract once per newly frozen segment.
    std::set<std::string_view> ids;
    std::map<std::string_view, std::string_view> pending;
    for (auto m : MessageRange(segment)) {
        // A complete scoped instruction is an immutable IR value as well.
        // Endpoint admission, not freezing, selects whether it is projected.
        IR_REQUIRE(m.state == State::complete, "unclosed frozen message");
        IR_REQUIRE(ids.insert(m.message_id).second, "duplicate frozen segment identity");
        bool has_calls = false;
        for (auto part = m.parts.begin(); part != m.parts.end(); ++part) {
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(*part), "unresolved frozen artifact");
            if (auto* call = std::get_if<ToolCall>(&*part)) {
                if (!has_calls) {
                    IR_REQUIRE(pending.empty(), "overlapping frozen tool batch");
                    has_calls = true;
                }
                IR_REQUIRE(pending.emplace(call->call_id, call->name).second,
                           "duplicate frozen tool call");
            } else if (auto* result = std::get_if<ToolResult>(&*part)) {
                auto it = pending.find(result->call_id);
                IR_REQUIRE(it != pending.end() && it->second == result->name,
                           "orphan frozen tool result");
                pending.erase(it);
            }
        }
    }
    IR_REQUIRE(pending.empty(), "unfinished frozen tool batch");
    return FrozenLeftRef(std::in_place,
                         FrozenLeftData{transfer::move(stamp), transfer::move(parent),
                                        transfer::move(segment), count, depth});
}
namespace {
Status validate_request(Request const* request) {
    IR_REQUIRE(bool(request->messages), "missing message batch");
    IR_REQUIRE(!(request->left && request->frozen_input), "conflicting frozen prefixes");
    for (auto m : MessageRange(request->messages))
        for (auto p = m.parts.begin(); p != m.parts.end(); ++p)
            IR_REQUIRE(!std::holds_alternative<ArtifactRef>(*p),
                       "unresolved artifact at request boundary");
    return validate_policy(&request->policy);
}
}
namespace {
Result<ToolDefinition> decode_tool_definition(Json input) {
    RecordReader t{transfer::move(input)};
    IR_STATUS(t.fields({"name", "description", "input_schema"}));
    IR_TRY(name, t.id("name"));
    IR_TRY(description, t.text("description"));
    IR_TRY(schema, t.take_object("input_schema"));
    return ToolDefinition{transfer::move(name), transfer::move(description),
                          transfer::move(schema)};
}
}
Result<ToolBatch> NativeValues::seal_tools(std::vector<ToolDefinition> tools) {
    std::set<std::string_view> names;
    for (auto tool = tools.cbegin(); tool != tools.cend(); ++tool) {
        IR_STATUS(identifier(tool->name));
        names.insert(tool->name);
        IR_REQUIRE(tool->input_schema.is_object(), "expected IR object");
    }
    bool unique_names = names.size() == tools.size();
    return ToolBatch(std::in_place, ToolSurface{transfer::move(tools), unique_names});
}
Result<ToolBatch> NativeValues::seal_provider_tools(std::vector<std::string> contracts) {
    std::vector<ToolDefinition> tools;
    tools.reserve(contracts.size());
    for (std::string_view bytes : contracts) {
        IR_TRY(document, parse_json(bytes));
        RecordReader provider{transfer::move(document)};
        IR_STATUS(provider.fields({"type", "function"}));
        IR_REQUIRE(*provider.field("type") == "function", "invalid frozen tool type");
        IR_TRY(tool, decode_tool_definition(provider.take("function")));
        IR_REQUIRE(tools.empty() || tools.back().name < tool.name, "unordered frozen tool names");
        tools.push_back(transfer::move(tool));
    }
    return ToolBatch(std::in_place, ToolSurface{transfer::move(tools), true});
}
Status Request::check_seal() const {
    return validate_request(this);
}
Result<RequestRef> NativeValues::seal_request(Request request) {
    IR_STATUS(request.check_seal());
    return RequestRef(std::in_place, transfer::move(request));
}
Result<RequestRef> decode_request(Json v, std::size_t hint) {
    return decode_request_with_prefix(transfer::move(v), {}, hint);
}
Result<RequestRef> decode_request_with_prefix(Json v, MessageBatch prefix, std::size_t hint) {
    return decode_request_with_tools(transfer::move(v), transfer::move(prefix), {}, hint);
}
Result<RequestRef> decode_request_with_tools(Json v, MessageBatch prefix, ToolBatch frozen,
                                             std::size_t hint) {
    return decode_request_with_input(transfer::move(v), transfer::move(prefix),
                                     transfer::move(frozen), {}, hint);
}
Result<RequestRef> decode_request_with_input(Json v, MessageBatch prefix, ToolBatch frozen,
                                             FrozenInput input, std::size_t hint) {
    return decode_request_with_policy(transfer::move(v), transfer::move(prefix),
                                      transfer::move(frozen), transfer::move(input), {}, hint);
}
namespace {
Result<MessageBatch> decode_suffix(Json suffix, MessageBatch prefix, std::size_t hint) {
    IR_REQUIRE(suffix.is_array(), "expected IR array");
    if (prefix && suffix.empty())
        return prefix;
    IR_TRY(messages, decode_messages(transfer::move(suffix), hint));
    if (!prefix || prefix->empty())
        return messages;
    if (messages->size() > std::numeric_limits<std::size_t>::max() - prefix->size())
        return Error{ErrorKind::limit, "request right message count overflow"};
    std::vector<Message> combined;
    combined.reserve(prefix->size() + messages->size());
    combined.insert(combined.end(), prefix->begin(), prefix->end());
    combined.insert(combined.end(), messages->begin(), messages->end());
    return NativeValues::seal_messages(transfer::move(combined));
}
Result<ToolBatch> decode_surface(Json* tools, ToolBatch frozen) {
    IR_STATUS(array(tools));
    if (frozen)
        IR_REQUIRE(tools->empty(), "conflicting frozen and inline tools");
    if (tools->empty())
        return frozen;
    std::vector<ToolDefinition> decoded;
    decoded.reserve(tools->size());
    for (auto t = tools->begin(); t != tools->end(); ++t) {
        IR_TRY(tool, decode_tool_definition(std::exchange(*t, {})));
        decoded.push_back(transfer::move(tool));
    }
    return NativeValues::seal_tools(transfer::move(decoded));
}
}
namespace {
Result<RequestRef> seal_envelope(RecordReader v, MessageBatch messages, ToolBatch frozen,
                                 FrozenInput input, std::optional<ResolvedPolicy> policy,
                                 ActiveInput active) {
    IR_TRY(tools, decode_surface(v.field("tools"), transfer::move(frozen)));
    IR_TRY(settings, decode_policy(v.take("policy"), policy));
    IR_TRY(model, v.optional_text("model_hint"));
    IR_TRY(scope, v.text("logical_scope_id"));
    // The legacy record's local data cannot become semantic request input.
    IR_STATUS(object(v.field("metadata")));
    IR_TRY(instructions, v.text("request_instructions"));
    return NativeValues::seal_request(Request{transfer::move(messages),
                                              transfer::move(tools),
                                              transfer::move(settings),
                                              transfer::move(model),
                                              transfer::move(scope),
                                              transfer::move(instructions),
                                              {},
                                              transfer::move(input),
                                              transfer::move(active)});
}
}
Result<RequestRef> decode_request_with_policy(Json document, MessageBatch prefix, ToolBatch frozen,
                                              FrozenInput input,
                                              std::optional<ResolvedPolicy> policy,
                                              std::size_t hint, ActiveInput active) {
    RecordReader v{transfer::move(document)};
    IR_REQUIRE(!input || !prefix, "conflicting native input pins");
    IR_REQUIRE(!active || !prefix, "conflicting native active pins");
    IR_STATUS(v.request_fields());

    IR_TRY(messages, decode_suffix(v.take("messages"), transfer::move(prefix), hint));
    return seal_envelope(transfer::move(v), transfer::move(messages), transfer::move(frozen),
                         transfer::move(input), policy, transfer::move(active));
}
Result<RequestRef> decode_request_with_tail(Json document, MessageBatch tail, ToolBatch frozen,
                                            FrozenInput input, std::optional<ResolvedPolicy> policy,
                                            ActiveInput active) {
    RecordReader v{transfer::move(document)};
    IR_STATUS(v.request_fields());
    auto suffix = v.take("messages");
    IR_REQUIRE(suffix.is_array() && suffix.empty(),
               "conflicting wire messages and pinned replay tail");
    return seal_envelope(transfer::move(v), transfer::move(tail), transfer::move(frozen),
                         transfer::move(input), policy, transfer::move(active));
}
namespace {
Result<Json> encode_request_impl(Request const* request, OwnerEncoding owner_encoding) {
    auto encode = [owner_encoding](MessageView message) {
        return owner_encoding == OwnerEncoding::record ? encode_message(message)
                                                       : encode_semantic_message(message);
    };
    IR_STATUS(validate_request(request));
    Json tools = Json::array();
    auto definitions = tool_definitions(&request->tools);
    for (auto t = definitions.begin(); t != definitions.end(); ++t)
        tools.push_back({{"name", t->name},
                         {"description", t->description},
                         {"input_schema", t->input_schema}});
    // Explicit compatibility/debug boundary: flattening here is deliberate.
    // Native generation does not call this function for L/R requests.
    Json messages = Json::array();
    auto count = request->messages->size();
    if (request->left) {
        auto left_count = request->left->message_count();
        if (left_count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += left_count;
    }
    if (request->frozen_input) {
        if (request->frozen_input->count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += request->frozen_input->count;
    }
    if (request->active_input) {
        if (request->active_input->count > std::numeric_limits<std::size_t>::max() - count)
            return Error{ErrorKind::limit, "request message count overflow"};
        count += request->active_input->count;
    }
    messages.get_ptr<Json::array_t*>()->reserve(count);
    if (request->frozen_input)
        for (auto slice : request->frozen_input->slices())
            for (auto m : slice.messages()) {
                IR_TRY(value, encode(m));
                messages.push_back(transfer::move(value));
            }
    if (request->left) {
        std::vector<FrozenLeftRef> chain;
        chain.push_back(request->left);
        while (auto parent = chain.back()->parent())
            chain.push_back(transfer::move(parent));
        for (std::size_t index = chain.size(); index > 0; --index) {
            // The owning immutable batch is explicitly allowed to escape the
            // scoped read; no borrowed error/view escapes the lease.
            auto segment = chain[index - 1]->segment();
            for (auto m : MessageRange(segment)) {
                IR_TRY(value, encode(m));
                messages.push_back(transfer::move(value));
            }
        }
    }
    if (request->active_input)
        for (auto slice : request->active_input->slices())
            for (auto m : slice.messages()) {
                IR_TRY(value, encode(m));
                messages.push_back(transfer::move(value));
            }
    for (auto m : MessageRange(request->messages)) {
        IR_TRY(value, encode(m));
        messages.push_back(transfer::move(value));
    }
    return Json{{"messages", transfer::move(messages)},
                {"tools", transfer::move(tools)},
                {"policy", encode_policy(&request->policy)},
                {"model_hint", nullable(&request->model_hint)},
                {"logical_scope_id", request->logical_scope_id},
                {"metadata", Json::object()},
                {"request_instructions", request->request_instructions}};
}
}
Result<Json> encode_request(Request const* request) {
    return encode_request_impl(request, OwnerEncoding::semantic);
}
Result<LegacyRequestRecord> decode_request_record(Json document, std::size_t hint) {
    RecordReader v{transfer::move(document)};
    IR_REQUIRE(v.source.is_object() && v.source.contains("metadata"),
               "missing legacy request metadata");
    IR_TRY(owner, v.take_object("metadata"));
    Json::object().swap(v.source["metadata"]);
    IR_TRY(semantic, decode_request(transfer::move(v).source, hint));
    return LegacyRequestRecord{transfer::move(semantic), transfer::move(owner)};
}
Result<Json> encode_request_record(Request const* request, Json owner_metadata) {
    IR_REQUIRE(owner_metadata.is_object(), "expected IR object");
    IR_TRY(value, encode_request_impl(request, OwnerEncoding::record));
    value["metadata"].swap(owner_metadata);
    return value;
}
namespace {
Result<std::int64_t> integer(Json const* j) {
    if (j->is_number_unsigned()) {
        auto u = j->get<std::uint64_t>();
        IR_REQUIRE(u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()),
                   "IR integer overflow");
        return static_cast<std::int64_t>(u);
    }
    IR_REQUIRE(j->is_number_integer(), "expected IR integer");
    return j->get<std::int64_t>();
}
Result<CounterValue> number(Json const* j) {
    if (j->is_number_unsigned())
        return CounterValue{j->get<std::uint64_t>()};
    if (j->is_number_integer())
        return CounterValue{j->get<std::int64_t>()};
    IR_REQUIRE(j->is_number_float(), "expected IR number");
    auto x = j->get<double>();
    IR_REQUIRE(std::isfinite(x), "nonfinite IR number");
    return CounterValue{x};
}
Result<Usage> decode_usage(Json document) {
    RecordReader v{transfer::move(document)};
    IR_STATUS(v.fields({"input_tokens", "uncached_input_tokens", "cached_input_tokens",
                        "cache_write_input_tokens", "output_tokens", "reasoning_tokens",
                        "reasoning_tokens_reported", "cost", "reported", "usage_anomaly",
                        "reported_fields", "raw_counters", "raw_input_tokens", "input_accounting",
                        "final"}));

    IR_TRY(input_tokens, integer(v.field("input_tokens")));
    IR_TRY(uncached_input_tokens, integer(v.field("uncached_input_tokens")));
    IR_TRY(cached_input_tokens, integer(v.field("cached_input_tokens")));
    IR_TRY(cache_write_input_tokens, integer(v.field("cache_write_input_tokens")));
    IR_TRY(output_tokens, integer(v.field("output_tokens")));
    IR_TRY(reasoning_tokens, integer(v.field("reasoning_tokens")));
    IR_TRY(reasoning_tokens_reported, v.boolean("reasoning_tokens_reported"));
    auto* cost_field = v.field("cost");
    IR_REQUIRE(cost_field->is_number(), "invalid cost");
    auto cost = cost_field->get<double>();
    IR_REQUIRE(std::isfinite(cost), "nonfinite cost");
    IR_TRY(reported, v.boolean("reported"));
    IR_TRY(usage_anomaly, v.text("usage_anomaly"));
    IR_TRY(reported_fields, v.texts("reported_fields"));
    std::vector<Counter> raw_counters;
    auto* counters = v.field("raw_counters");
    IR_STATUS(array(counters));
    raw_counters.reserve(counters->size());
    for (auto c = counters->begin(); c != counters->end(); ++c) {
        IR_STATUS(array(&*c));
        IR_REQUIRE(c->size() == 2, "invalid raw counter");
        IR_TRY(key, take_string(&(*c)[0]));
        IR_TRY(value, number(&(*c)[1]));
        raw_counters.push_back({transfer::move(key), transfer::move(value)});
    }
    std::optional<std::int64_t> raw_input_tokens;
    auto* raw = v.field("raw_input_tokens");
    if (!raw->is_null()) {
        IR_TRY(input, integer(raw));
        raw_input_tokens.emplace(input);
    }
    IR_TRY(input_accounting, v.text("input_accounting"));
    IR_TRY(final, v.boolean("final"));
    return Usage{input_tokens,
                 uncached_input_tokens,
                 cached_input_tokens,
                 cache_write_input_tokens,
                 output_tokens,
                 reasoning_tokens,
                 reasoning_tokens_reported,
                 cost,
                 reported,
                 transfer::move(usage_anomaly),
                 transfer::move(reported_fields),
                 transfer::move(raw_counters),
                 raw_input_tokens,
                 transfer::move(input_accounting),
                 final};
}
Json encode_usage(Usage const* u) {
    Json raw = Json::array();
    for (auto c = u->raw_counters.cbegin(); c != u->raw_counters.cend(); ++c)
        raw.push_back(
            Json::array({c->name, std::visit([](auto n) -> Json { return n; }, c->value)}));
    return {{"input_tokens", u->input_tokens},
            {"uncached_input_tokens", u->uncached_input_tokens},
            {"cached_input_tokens", u->cached_input_tokens},
            {"cache_write_input_tokens", u->cache_write_input_tokens},
            {"output_tokens", u->output_tokens},
            {"reasoning_tokens", u->reasoning_tokens},
            {"reasoning_tokens_reported", u->reasoning_tokens_reported},
            {"cost", u->cost},
            {"reported", u->reported},
            {"usage_anomaly", u->usage_anomaly},
            {"reported_fields", u->reported_fields},
            {"raw_counters", transfer::move(raw)},
            {"raw_input_tokens", nullable(&u->raw_input_tokens)},
            {"input_accounting", u->input_accounting},
            {"final", u->final}};
}
} // namespace
Json encode_usage_facts(Usage const* usage) {
    return encode_usage(usage);
}
namespace {
Status validate_response(Response const* response) {
    IR_STATUS(validate_message_record(MessageView(lease::access::make_ro(response->message))));
    IR_REQUIRE(response->message.role == Role::assistant, "non-assistant response");
    IR_STATUS(valid_enum(response->finish_reason, Finish_names));
    IR_REQUIRE(std::isfinite(response->usage.cost), "nonfinite cost");
    for (auto raw = response->usage.raw_counters.cbegin();
         raw != response->usage.raw_counters.cend(); ++raw) {
        IR_REQUIRE(!raw->value.valueless_by_exception(), "invalid raw counter");
        if (auto* d = std::get_if<double>(&raw->value))
            IR_REQUIRE(std::isfinite(*d), "nonfinite raw counter");
    }
    return {};
}
}
Result<WireUnitBatchRef> NativeValues::seal_wire_units(std::vector<WireUnit> units) {
    if (units.empty() || units.size() == std::numeric_limits<std::size_t>::max() ||
        std::any_of(units.begin(), units.end(), [](auto unit) {
            return unit.region > WireComponent::unknown || unit.digest.bytes == 0;
        }))
        return Error{ErrorKind::schema, "invalid native wire unit batch"};
    return WireUnitBatchRef(std::in_place, transfer::move(units));
}
Result<WireDescriptionRef> NativeValues::seal_wire_description(WireDescriptionData data) {
    std::uint64_t count = 0, non_dynamic = 0;
    for (auto slice : data.slices) {
        if (!slice.batch || slice.begin >= slice.end || slice.end > slice.batch->size() ||
            slice.size() > std::numeric_limits<std::uint64_t>::max() - count)
            return Error{ErrorKind::schema, "invalid native wire unit slice"};
        count += slice.size();
        non_dynamic += slice.non_dynamic(slice.begin, slice.end);
    }
    if (data.count != count || data.non_dynamic != non_dynamic ||
        std::any_of(data.components.begin(), data.components.end(),
                    [](auto item) { return item.bytes < 2; }))
        return Error{ErrorKind::schema, "invalid native wire description extent"};
    return WireDescriptionRef(std::in_place, transfer::move(data));
}
Status Response::import_record() {
    IR_STATUS(message.import_conversation_record());
    IR_STATUS(import_provider_commitments(&message));
    IR_STATUS(import_replay_controls(&message));
    return validate_response(this);
}
Result<ResponseRef> NativeValues::seal_response(Response response) {
    IR_STATUS(response.import_record());
    return ResponseRef(std::in_place, transfer::move(response));
}
Result<ResponseRef> decode_response(Json document) {
    RecordReader v{transfer::move(document)};
    IR_STATUS(v.fields({"message", "finish_reason", "usage", "provider_response_count",
                        "provider_generation_id", "returned_model", "actual_provider",
                        "service_tier", "reasoning_context", "attempt_ids"}));

    IR_TRY(message, decode_message(v.take("message")));
    IR_TRY(finish_reason, parse_enum(v.field("finish_reason"), Finish_names));
    IR_TRY(usage, decode_usage(v.take("usage")));
    IR_TRY(provider_response_count, v.natural("provider_response_count"));
    IR_TRY(provider_generation_id, v.text("provider_generation_id"));
    IR_TRY(returned_model, v.text("returned_model"));
    IR_TRY(actual_provider, v.text("actual_provider"));
    IR_TRY(service_tier, v.text("service_tier"));
    IR_TRY(reasoning_context, v.text("reasoning_context"));
    IR_TRY(attempt_ids, v.texts("attempt_ids"));
    return NativeValues::seal_response(Response{
        transfer::move(message), finish_reason, transfer::move(usage), provider_response_count,
        transfer::move(provider_generation_id), transfer::move(returned_model),
        transfer::move(actual_provider), transfer::move(service_tier), transfer::move(attempt_ids),
        transfer::move(reasoning_context)});
}
namespace {
Json encode_validated_response(Response const* r, ReplayEncoding replay_encoding,
                               PartsEncoding parts_encoding = PartsEncoding::full) {
    auto message = encode_validated_message(MessageView(lease::access::make_ro(r->message)),
                                            replay_encoding, parts_encoding);
    return Json{{"message", transfer::move(message)},
                {"finish_reason", *name(r->finish_reason, Finish_names)},
                {"usage", encode_usage(&r->usage)},
                {"provider_response_count", r->provider_response_count},
                {"provider_generation_id", r->provider_generation_id},
                {"returned_model", r->returned_model},
                {"actual_provider", r->actual_provider},
                {"service_tier", r->service_tier},
                {"reasoning_context", r->reasoning_context},
                {"attempt_ids", r->attempt_ids}};
}
}
Result<Json> encode_response(Response const* r) {
    IR_STATUS(validate_response(r));
    return encode_validated_response(r, ReplayEncoding::full);
}
Result<ResponseFacts> encode_response_facts(ResponseRef response) {
    IR_REQUIRE(response && response->message.replay, "missing response replay facts");
    auto semantic = encode_validated_response(response.get(), ReplayEncoding::omitted);
    auto const* replay = &*response->message.replay;
    return ResponseFacts{
        transfer::move(semantic),
        {replay->shape, replay->endpoint_id, replay->model_id, replay->source_payload.has_value()}};
}
std::optional<std::string_view> finish_name(Finish value) noexcept {
    return name(value, Finish_names);
}
Result<ClassifiedTerminalIndex> encode_classified_terminal_index(ResponseRef response) {
    IR_REQUIRE(response && response->message.replay, "missing terminal replay facts");
    auto semantic =
        encode_validated_response(response.get(), ReplayEncoding::omitted, PartsEncoding::omitted);
    auto const* replay = &*response->message.replay;
    TerminalPartsIndex facts;
    bool nonblank = false;
    auto parts = std::span<Part const>(response->message.parts);
    facts.count = parts.size();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (auto* text = std::get_if<Text>(&parts[i])) {
            facts.answer_bytes += text->text.size();
            if (!nonblank)
                nonblank = utf8::first_nonspace(text->text) != text->text.size();
        } else if (auto* thought = std::get_if<Reasoning>(&parts[i]))
            facts.reasoning_bytes += thought->text.size();
        else if (auto* call = std::get_if<ToolCall>(&parts[i])) {
            IR_REQUIRE(std::ranges::find(facts.calls, call->call_id, &ToolCallLocator::call_id) ==
                           facts.calls.end(),
                       "duplicate native terminal tool identity");
            facts.calls.push_back({call->call_id, i});
        }
    }
    return ClassifiedTerminalIndex{
        {transfer::move(semantic),
         {replay->shape, replay->endpoint_id, replay->model_id, replay->source_payload.has_value()},
         transfer::move(facts)},
        nonblank};
}
Result<TerminalIndex> encode_terminal_index(ResponseRef response) {
    IR_TRY(classified, encode_classified_terminal_index(transfer::move(response)));
    return transfer::move(classified).index;
}
Result<TerminalFacts> encode_terminal_facts(ResponseRef response) {
    IR_TRY(index, encode_terminal_index(response));
    TerminalPartsFacts facts{index.parts.count, {}, {}, std::exchange(index.parts.calls, {})};
    facts.text.reserve(index.parts.answer_bytes);
    facts.reasoning.reserve(index.parts.reasoning_bytes);
    for (auto part = response->message.parts.cbegin(); part != response->message.parts.cend();
         ++part) {
        if (auto* text = std::get_if<Text>(&*part))
            facts.text += text->text;
        else if (auto* thought = std::get_if<Reasoning>(&*part))
            facts.reasoning += thought->text;
    }
    return TerminalFacts{std::exchange(index.semantic, {}), transfer::move(index).replay,
                         transfer::move(facts)};
}
Result<bool> response_replay_contains(ResponseRef response, ReplayMember member,
                                      std::string_view key) {
    IR_REQUIRE(response && response->message.replay, "missing native response replay");
    auto const* replay = &*response->message.replay;
    if (member == ReplayMember::canonical)
        return replay->payload.contains(key);
    IR_REQUIRE(member == ReplayMember::source && replay->source_payload,
               "missing native response replay source");
    return replay->source_payload->contains(key);
}
Result<Json> read_response_parts(ResponseRef response) {
    IR_REQUIRE(response, "missing native response pin");
    Json parts = Json::array();
    for (auto part = response->message.parts.cbegin(); part != response->message.parts.cend();
         ++part)
        parts.push_back(encode_part(&*part));
    return parts;
}
Result<Json> read_response_tool_call(ResponseRef response, std::size_t index, std::string call_id) {
    return visit_response_tool_call(transfer::move(response), index, call_id, encode_tool_call);
}
#undef IR_REQUIRE
#undef IR_STATUS
#undef IR_TRY
} // namespace pal::native_v1::ir
