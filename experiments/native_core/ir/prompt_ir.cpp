#include "pal_native/prompt_ir.hpp"
#include <map>
#include <set>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace pal::native_v1::ir {
namespace {
// Public nlohmann SAX interface performs parsing; this value sink retains
// order and rejects silent integer-to-double narrowing and duplicate keys.
struct Builder final : nlohmann::json_sax<Json> {
    Json root;
    struct Frame {
        Json* value;
        std::optional<std::string> key;
    };
    std::vector<Frame> stack;
    std::size_t nodes = 0;
    bool have_root = false;
    Json& add(Json value) {
        if (++nodes > 2'000'000)
            throw SchemaError("IR JSON node limit");
        if (stack.empty()) {
            if (have_root)
                throw SchemaError("duplicate JSON root");
            have_root = true;
            root = std::move(value);
            return root;
        }
        auto& frame = stack.back();
        if (frame.value->is_array()) {
            frame.value->push_back(std::move(value));
            return frame.value->back();
        }
        if (!frame.key || frame.value->contains(*frame.key))
            throw SchemaError("duplicate or missing JSON key");
        auto key = std::move(*frame.key);
        frame.key.reset();
        return (*frame.value)[key] = std::move(value);
    }
    bool null() override {
        add(nullptr);
        return true;
    }
    bool boolean(bool value) override {
        add(value);
        return true;
    }
    bool number_integer(number_integer_t value) override {
        add(value);
        return true;
    }
    bool number_unsigned(number_unsigned_t value) override {
        add(value);
        return true;
    }
    bool number_float(number_float_t value, string_t const& token) override {
        if (!std::isfinite(value) || token.find_first_of(".eE") == token.npos)
            throw SchemaError("JSON number outside native range");
        add(value);
        return true;
    }
    bool string(string_t& value) override {
        add(std::move(value));
        return true;
    }
    bool binary(binary_t&) override {
        return false;
    }
    bool start_object(std::size_t) override {
        push(add(Json::object()));
        return true;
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
        push(add(Json::array()));
        return true;
    }
    bool end_array() override {
        stack.pop_back();
        return true;
    }
    bool parse_error(std::size_t, std::string const&, nlohmann::detail::exception const&) override {
        return false;
    }
    void push(Json& value) {
        if (stack.size() >= 128)
            throw SchemaError("IR JSON depth limit");
        stack.push_back({&value, {}});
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
void require(bool condition, char const* what) {
    if (!condition)
        throw SchemaError(what);
}
void object(Json const& j) {
    require(j.is_object(), "expected IR object");
}
void array(Json const& j) {
    require(j.is_array(), "expected IR array");
}
void fields(Json const& j, std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional = {}) {
    object(j);
    for (auto const& key : required)
        require(j.contains(key), "missing IR field");
    for (auto it = j.begin(); it != j.end(); ++it)
        require(std::find(required.begin(), required.end(), it.key()) != required.end() ||
                    std::find(optional.begin(), optional.end(), it.key()) != optional.end(),
                "unknown IR field");
}
Json& field(Json& j, char const* key) {
    object(j);
    auto it = j.find(key);
    require(it != j.end(), "missing IR field");
    return *it;
}
std::string text(Json& v) {
    require(v.is_string(), "expected IR string");
    return std::move(v.get_ref<std::string&>());
}
std::string text(Json& j, char const* k) {
    return text(field(j, k));
}
void identifier(std::string const& value) {
    require(value.find_first_not_of(" \t\r\n\v\f") != value.npos, "empty IR identity");
}
std::string id(Json& j, char const* k) {
    auto v = text(j, k);
    identifier(v);
    return v;
}
std::optional<std::string> optional_text(Json& j, char const* k) {
    auto& v = field(j, k);
    if (v.is_null())
        return {};
    return text(v);
}
Json take_object(Json& j, char const* k) {
    auto& v = field(j, k);
    object(v);
    return std::move(v);
}
std::optional<Json> optional_object(Json& j, char const* k) {
    auto& v = field(j, k);
    if (v.is_null())
        return {};
    object(v);
    return std::move(v);
}
bool boolean(Json& j, char const* k) {
    auto& v = field(j, k);
    require(v.is_boolean(), "expected IR boolean");
    return v.get<bool>();
}
std::uint64_t natural(Json& v) {
    if (v.is_number_unsigned())
        return v.get<std::uint64_t>();
    require(v.is_number_integer(), "expected IR integer");
    auto n = v.get<std::int64_t>();
    require(n >= 0, "negative IR integer");
    return static_cast<std::uint64_t>(n);
}
std::uint64_t natural(Json& j, char const* k, bool positive = false) {
    auto n = natural(field(j, k));
    require(!positive || n, "nonpositive IR bound");
    return n;
}
std::vector<std::string> texts(Json& j, char const* k) {
    auto& v = field(j, k);
    array(v);
    std::vector<std::string> out;
    out.reserve(v.size());
    for (auto& item : v)
        out.push_back(text(item));
    return out;
}
template <class E, std::size_t N>
E parse_enum(Json& v, std::array<std::pair<E, std::string_view>, N> const& names) {
    require(v.is_string(), "expected IR enum");
    auto const& s = v.get_ref<std::string const&>();
    for (auto [e, name] : names)
        if (s == name)
            return e;
    throw SchemaError("unknown IR enum value");
}
template <class E, std::size_t N>
std::string_view name(E value, std::array<std::pair<E, std::string_view>, N> const& names) {
    for (auto [e, s] : names)
        if (value == e)
            return s;
    throw SchemaError("invalid IR enum value");
}
template <class T> Json nullable(std::optional<T> const& v) {
    return v ? Json(*v) : Json(nullptr);
}
SnapshotRef snapshot(Json v) {
    fields(v, {"snapshot_id", "path", "digest", "size_bytes", "origin_call_id", "coverage"});
    return {id(v, "snapshot_id"),     text(v, "path"),           text(v, "digest"),
            natural(v, "size_bytes"), text(v, "origin_call_id"), text(v, "coverage")};
}
Json encode_snapshot(SnapshotRef const& v) {
    return {{"snapshot_id", v.snapshot_id},
            {"path", v.path},
            {"digest", v.digest},
            {"size_bytes", v.size_bytes},
            {"origin_call_id", v.origin_call_id},
            {"coverage", v.coverage}};
}
Part decode_part(Json v) {
    auto const& kind_value = field(v, "kind");
    require(kind_value.is_string(), "expected IR part kind");
    auto kind = kind_value.get<std::string>();
    if (kind == "text") {
        fields(v, {"kind", "text"});
        return Text{text(v, "text")};
    }
    if (kind == "image") {
        fields(v, {"kind", "source", "media_type"});
        return Image{text(v, "source"), optional_text(v, "media_type")};
    }
    if (kind == "artifact_ref") {
        fields(v, {"kind", "artifact_id", "artifact_kind", "file_name", "summary", "status",
                   "available_actions"});
        return ArtifactRef{id(v, "artifact_id"), text(v, "artifact_kind"),
                           text(v, "file_name"), text(v, "summary"),
                           text(v, "status"),    texts(v, "available_actions")};
    }
    if (kind == "reasoning") {
        fields(v, {"kind", "text", "redacted"});
        return Reasoning{text(v, "text"), boolean(v, "redacted")};
    }
    if (kind == "tool_call") {
        fields(v, {"kind", "call_id", "name", "arguments"});
        return ToolCall{id(v, "call_id"), id(v, "name"), take_object(v, "arguments")};
    }
    if (kind == "tool_result") {
        fields(v,
               {"kind", "call_id", "name", "content", "ok", "status", "structured",
                "context_delivery", "replay_result_ref", "snapshot_refs"},
               {"effect"});
        ToolResult r;
        r.call_id = id(v, "call_id");
        r.name = id(v, "name");
        r.content = text(v, "content");
        r.ok = boolean(v, "ok");
        r.status = text(v, "status");
        r.structured = optional_object(v, "structured");
        r.context_delivery = optional_object(v, "context_delivery");
        r.replay_result_ref = text(v, "replay_result_ref");
        auto& refs = field(v, "snapshot_refs");
        array(refs);
        r.snapshot_refs.reserve(refs.size());
        for (auto& ref : refs)
            r.snapshot_refs.push_back(snapshot(std::move(ref)));
        if (auto it = v.find("effect"); it != v.end() && !it->is_null())
            r.effect = parse_enum(*it, Effect_names);
        return r;
    }
    throw SchemaError("unknown IR part kind");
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
                return {{"kind", "tool_call"},
                        {"call_id", v.call_id},
                        {"name", v.name},
                        {"arguments", v.arguments}};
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
                    out["effect"] = name(*v.effect, Effect_names);
                return out;
            }
        },
        p);
}
void validate_message(Message const& m) {
    identifier(m.message_id);
    object(m.metadata);
    require(!m.replay || m.role == Role::assistant, "replay requires assistant role");
    if (m.replay) {
        identifier(m.replay->shape.value);
        identifier(m.replay->endpoint_id);
        identifier(m.replay->model_id);
        object(m.replay->payload);
        if (m.replay->source_payload)
            object(*m.replay->source_payload);
    }
    if (m.instruction_scope == Scope::next_user_message)
        require((m.role == Role::system || m.role == Role::developer) && !m.parts.empty() &&
                    std::all_of(m.parts.begin(), m.parts.end(),
                                [](auto const& p) { return std::holds_alternative<Text>(p); }),
                "invalid turn-scoped instruction");
    for (auto const& p : m.parts) {
        if (std::holds_alternative<Reasoning>(p) || std::holds_alternative<ToolCall>(p))
            require(m.role == Role::assistant, "assistant part on wrong role");
        else if (std::holds_alternative<ToolResult>(p))
            require(m.role == Role::tool, "tool result on wrong role");
        else if (std::holds_alternative<ArtifactRef>(p))
            require(m.role == Role::user, "artifact on wrong role");
        std::visit(
            [](auto const& v) {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, ArtifactRef>)
                    identifier(v.artifact_id);
                else if constexpr (std::is_same_v<T, ToolCall>) {
                    identifier(v.call_id);
                    identifier(v.name);
                    object(v.arguments);
                } else if constexpr (std::is_same_v<T, ToolResult>) {
                    identifier(v.call_id);
                    identifier(v.name);
                    if (v.structured)
                        object(*v.structured);
                    if (v.context_delivery)
                        object(*v.context_delivery);
                    for (auto const& ref : v.snapshot_refs)
                        identifier(ref.snapshot_id);
                }
            },
            p);
    }
}
Policy decode_policy(Json v) {
    fields(v, {"max_output_tokens", "temperature", "thinking_level", "thinking_budget_tokens",
               "tool_choice", "thinking_selection", "reasoning_context"});
    Policy p;
    p.max_output_tokens = natural(v, "max_output_tokens", true);
    auto& temp = field(v, "temperature");
    if (!temp.is_null()) {
        require(temp.is_number(), "invalid temperature");
        p.temperature = temp.get<double>();
        require(std::isfinite(*p.temperature), "nonfinite temperature");
    }
    auto& thinking = field(v, "thinking_level");
    if (!thinking.is_null())
        p.thinking_level = parse_enum(thinking, Thinking_names);
    auto& budget = field(v, "thinking_budget_tokens");
    if (!budget.is_null()) {
        auto n = natural(budget);
        require(n > 0, "invalid thinking budget");
        p.thinking_budget_tokens = n;
    }
    p.tool_choice = text(v, "tool_choice");
    p.thinking_selection = parse_enum(field(v, "thinking_selection"), ThinkingSelection_names);
    auto& reasoning = field(v, "reasoning_context");
    if (!reasoning.is_null())
        p.reasoning_context = parse_enum(reasoning, ReasoningContext_names);
    return p;
}
Json encode_policy(Policy const& p) {
    require(p.max_output_tokens > 0, "nonpositive output bound");
    require(!p.temperature || std::isfinite(*p.temperature), "nonfinite temperature");
    require(!p.thinking_budget_tokens || *p.thinking_budget_tokens > 0,
            "nonpositive thinking bound");
    return {{"max_output_tokens", p.max_output_tokens},
            {"temperature", nullable(p.temperature)},
            {"thinking_level",
             p.thinking_level ? Json(name(*p.thinking_level, Thinking_names)) : Json(nullptr)},
            {"thinking_budget_tokens", nullable(p.thinking_budget_tokens)},
            {"tool_choice", p.tool_choice},
            {"thinking_selection", name(p.thinking_selection, ThinkingSelection_names)},
            {"reasoning_context", p.reasoning_context
                                      ? Json(name(*p.reasoning_context, ReasoningContext_names))
                                      : Json(nullptr)}};
}
} // namespace
Json parse_json(std::string_view input) {
    require(input.size() <= 128 * 1024 * 1024, "IR JSON byte limit");
    Builder builder;
    if (!Json::sax_parse(input.begin(), input.end(), &builder) || !builder.have_root ||
        !builder.stack.empty())
        throw SchemaError("invalid canonical IR JSON");
    return std::move(builder.root);
}
Message decode_message(Json v) {
    fields(v,
           {"role", "parts", "message_id", "state", "semantic_kind", "prompt_region", "replay",
            "metadata"},
           {"instruction_scope"});
    Message m;
    m.role = parse_enum(field(v, "role"), Role_names);
    m.message_id = id(v, "message_id");
    m.state = parse_enum(field(v, "state"), State_names);
    m.semantic_kind = text(v, "semantic_kind");
    m.prompt_region = parse_enum(field(v, "prompt_region"), Region_names);
    auto& parts = field(v, "parts");
    array(parts);
    m.parts.reserve(parts.size());
    for (auto& p : parts)
        m.parts.push_back(decode_part(std::move(p)));
    auto& r = field(v, "replay");
    if (!r.is_null()) {
        fields(r, {"wire_shape", "endpoint_id", "model_id", "payload", "source_payload"});
        m.replay = Replay{{id(r, "wire_shape")},
                          id(r, "endpoint_id"),
                          id(r, "model_id"),
                          take_object(r, "payload"),
                          optional_object(r, "source_payload")};
    }
    m.metadata = take_object(v, "metadata");
    if (auto it = v.find("instruction_scope"); it != v.end())
        m.instruction_scope = parse_enum(*it, Scope_names);
    validate_message(m);
    return m;
}
Json encode_message(Message const& m) {
    validate_message(m);
    Json parts = Json::array();
    for (auto const& p : m.parts)
        parts.push_back(encode_part(p));
    Json replay = nullptr;
    if (m.replay)
        replay = {{"wire_shape", m.replay->shape.value},
                  {"endpoint_id", m.replay->endpoint_id},
                  {"model_id", m.replay->model_id},
                  {"payload", m.replay->payload},
                  {"source_payload", nullable(m.replay->source_payload)}};
    Json v = {
        {"role", name(m.role, Role_names)}, {"parts", std::move(parts)},
        {"message_id", m.message_id},       {"state", name(m.state, State_names)},
        {"semantic_kind", m.semantic_kind}, {"prompt_region", name(m.prompt_region, Region_names)},
        {"replay", std::move(replay)},      {"metadata", m.metadata}};
    if (m.instruction_scope != Scope::persistent)
        v["instruction_scope"] = name(m.instruction_scope, Scope_names);
    return v;
}
MessageBatch NativeValues::seal_messages(std::vector<Message> values) {
    for (auto const& m : values)
        validate_message(m);
    return MessageBatch(std::make_shared<const std::vector<Message>>(std::move(values)));
}
MessageBatch decode_messages(Json v, std::size_t hint) {
    array(v);
    std::vector<Message> batch;
    batch.reserve(std::max(v.size(), std::min<std::size_t>(hint, 65536)));
    for (auto& m : v)
        batch.push_back(decode_message(std::move(m)));
    return NativeValues::seal_messages(std::move(batch));
}
Json encode_messages(MessageBatch const& batch) {
    require(bool(batch), "missing message batch");
    Json out = Json::array();
    out.get_ref<Json::array_t&>().reserve(batch->size());
    for (auto const& m : *batch)
        out.push_back(encode_message(m));
    return out;
}
FrozenLeftRef NativeValues::seal_left(LeftStamp stamp, MessageBatch segment, FrozenLeftRef parent) {
    identifier(stamp.incarnation);
    identifier(stamp.cut_id);
    require(bool(segment), "missing frozen segment");
    std::size_t count = segment->size(), depth = 1;
    if (parent) {
        require(!segment->empty(), "empty left promotion");
        parent->read([&](FrozenLeftData const& prior) {
            require(stamp.incarnation == prior.stamp.incarnation &&
                        stamp.left_generation == prior.stamp.left_generation &&
                        stamp.cut_revision > prior.stamp.cut_revision &&
                        stamp.cut_id != prior.stamp.cut_id,
                    "stale left promotion");
            require(prior.depth < 4096 &&
                        count <= std::numeric_limits<std::size_t>::max() - prior.message_count,
                    "frozen left bound");
            count += prior.message_count;
            depth += prior.depth;
        });
    }
    // The owner must already hold the L1 cut authority; this checks the
    // closed effective-message contract once per newly frozen segment.
    std::set<std::string_view> ids;
    std::map<std::string_view, std::string_view> pending;
    for (auto const& m : *segment) {
        require(m.state == State::complete && m.instruction_scope == Scope::persistent,
                "unclosed frozen message");
        require(ids.insert(m.message_id).second, "duplicate frozen segment identity");
        bool has_calls = false;
        for (auto const& part : m.parts) {
            require(!std::holds_alternative<ArtifactRef>(part), "unresolved frozen artifact");
            if (auto* call = std::get_if<ToolCall>(&part)) {
                if (!has_calls) {
                    require(pending.empty(), "overlapping frozen tool batch");
                    has_calls = true;
                }
                require(pending.emplace(call->call_id, call->name).second,
                        "duplicate frozen tool call");
            } else if (auto* result = std::get_if<ToolResult>(&part)) {
                auto it = pending.find(result->call_id);
                require(it != pending.end() && it->second == result->name,
                        "orphan frozen tool result");
                pending.erase(it);
            }
        }
    }
    require(pending.empty(), "unfinished frozen tool batch");
    return FrozenLeftRef(std::make_shared<const FrozenLeft>(
        FrozenLeftData{std::move(stamp), std::move(parent), std::move(segment), count, depth}));
}
RequestRef NativeValues::seal_request(Request request) {
    require(bool(request.messages), "missing message batch");
    object(request.metadata);
    for (auto const& m : *request.messages)
        for (auto const& p : m.parts)
            require(!std::holds_alternative<ArtifactRef>(p),
                    "unresolved artifact at request boundary");
    for (auto const& t : request.tools) {
        identifier(t.name);
        object(t.input_schema);
    }
    require(request.policy.max_output_tokens > 0, "nonpositive output bound");
    require(!request.policy.temperature || std::isfinite(*request.policy.temperature),
            "nonfinite temperature");
    require(!request.policy.thinking_budget_tokens || *request.policy.thinking_budget_tokens,
            "nonpositive thinking bound");
    return RequestRef(std::make_shared<const Request>(std::move(request)));
}
RequestRef decode_request(Json v, std::size_t hint) {
    fields(v, {"messages", "tools", "policy", "model_hint", "logical_scope_id", "metadata",
               "request_instructions"});
    Request request;
    request.messages = decode_messages(std::move(field(v, "messages")), hint);
    auto& tools = field(v, "tools");
    array(tools);
    request.tools.reserve(tools.size());
    for (auto& t : tools) {
        fields(t, {"name", "description", "input_schema"});
        request.tools.push_back(
            {id(t, "name"), text(t, "description"), take_object(t, "input_schema")});
    }
    request.policy = decode_policy(std::move(field(v, "policy")));
    request.model_hint = optional_text(v, "model_hint");
    request.logical_scope_id = text(v, "logical_scope_id");
    request.metadata = take_object(v, "metadata");
    request.request_instructions = text(v, "request_instructions");
    return NativeValues::seal_request(std::move(request));
}
Json encode_request(Request const& request) {
    require(bool(request.messages), "missing message batch");
    object(request.metadata);
    for (auto const& m : *request.messages)
        for (auto const& p : m.parts)
            require(!std::holds_alternative<ArtifactRef>(p),
                    "unresolved artifact at request boundary");
    Json tools = Json::array();
    for (auto const& t : request.tools) {
        identifier(t.name);
        object(t.input_schema);
        tools.push_back(
            {{"name", t.name}, {"description", t.description}, {"input_schema", t.input_schema}});
    }
    // Explicit compatibility/debug boundary: flattening here is deliberate.
    // Native generation does not call this function for L/R requests.
    Json messages = Json::array();
    auto count = request.messages->size();
    if (request.left) {
        auto left_count =
            request.left->read([](FrozenLeftData const& data) { return data.message_count; });
        require(left_count <= std::numeric_limits<std::size_t>::max() - count,
                "request message count overflow");
        count += left_count;
    }
    messages.get_ref<Json::array_t&>().reserve(count);
    if (request.left) {
        std::vector<FrozenLeftRef> chain;
        for (auto left = request.left; left;
             left = left->read([](FrozenLeftData const& data) { return data.parent; }))
            chain.push_back(left);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            (*it)->read([&](FrozenLeftData const& data) {
                for (auto const& m : *data.segment)
                    messages.push_back(encode_message(m));
            });
    }
    for (auto const& m : *request.messages)
        messages.push_back(encode_message(m));
    return {{"messages", std::move(messages)},
            {"tools", std::move(tools)},
            {"policy", encode_policy(request.policy)},
            {"model_hint", nullable(request.model_hint)},
            {"logical_scope_id", request.logical_scope_id},
            {"metadata", request.metadata},
            {"request_instructions", request.request_instructions}};
}
namespace {
std::int64_t integer(Json& j) {
    if (j.is_number_unsigned()) {
        auto u = j.get<std::uint64_t>();
        require(u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()),
                "IR integer overflow");
        return static_cast<std::int64_t>(u);
    }
    require(j.is_number_integer(), "expected IR integer");
    return j.get<std::int64_t>();
}
CounterValue number(Json& j) {
    if (j.is_number_unsigned())
        return j.get<std::uint64_t>();
    if (j.is_number_integer())
        return j.get<std::int64_t>();
    require(j.is_number_float(), "expected IR number");
    auto x = j.get<double>();
    require(std::isfinite(x), "nonfinite IR number");
    return x;
}
Usage decode_usage(Json v) {
    fields(v, {"input_tokens", "uncached_input_tokens", "cached_input_tokens",
               "cache_write_input_tokens", "output_tokens", "reasoning_tokens",
               "reasoning_tokens_reported", "cost", "reported", "usage_anomaly", "reported_fields",
               "raw_counters", "raw_input_tokens", "input_accounting", "final"});
    Usage u;
    u.input_tokens = integer(field(v, "input_tokens"));
    u.uncached_input_tokens = integer(field(v, "uncached_input_tokens"));
    u.cached_input_tokens = integer(field(v, "cached_input_tokens"));
    u.cache_write_input_tokens = integer(field(v, "cache_write_input_tokens"));
    u.output_tokens = integer(field(v, "output_tokens"));
    u.reasoning_tokens = integer(field(v, "reasoning_tokens"));
    u.reasoning_tokens_reported = boolean(v, "reasoning_tokens_reported");
    auto& cost = field(v, "cost");
    require(cost.is_number(), "invalid cost");
    u.cost = cost.get<double>();
    require(std::isfinite(u.cost), "nonfinite cost");
    u.reported = boolean(v, "reported");
    u.usage_anomaly = text(v, "usage_anomaly");
    u.reported_fields = texts(v, "reported_fields");
    auto& counters = field(v, "raw_counters");
    array(counters);
    u.raw_counters.reserve(counters.size());
    for (auto& c : counters) {
        array(c);
        require(c.size() == 2, "invalid raw counter");
        u.raw_counters.push_back({text(c[0]), number(c[1])});
    }
    auto& raw = field(v, "raw_input_tokens");
    if (!raw.is_null())
        u.raw_input_tokens = integer(raw);
    u.input_accounting = text(v, "input_accounting");
    u.final = boolean(v, "final");
    return u;
}
Json encode_usage(Usage const& u) {
    require(std::isfinite(u.cost), "nonfinite cost");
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
ResponseRef NativeValues::seal_response(Response response) {
    validate_message(response.message);
    require(response.message.role == Role::assistant, "non-assistant response");
    require(std::isfinite(response.usage.cost), "nonfinite cost");
    for (auto const& raw : response.usage.raw_counters)
        if (auto* d = std::get_if<double>(&raw.value))
            require(std::isfinite(*d), "nonfinite raw counter");
    return ResponseRef(std::make_shared<const Response>(std::move(response)));
}
ResponseRef decode_response(Json v) {
    fields(v, {"message", "finish_reason", "usage", "provider_response_count",
               "provider_generation_id", "returned_model", "actual_provider", "service_tier",
               "reasoning_context", "attempt_ids"});
    Response r;
    r.message = decode_message(std::move(field(v, "message")));
    require(r.message.role == Role::assistant, "non-assistant response");
    r.finish_reason = parse_enum(field(v, "finish_reason"), Finish_names);
    r.usage = decode_usage(std::move(field(v, "usage")));
    r.provider_response_count = natural(v, "provider_response_count");
    r.provider_generation_id = text(v, "provider_generation_id");
    r.returned_model = text(v, "returned_model");
    r.actual_provider = text(v, "actual_provider");
    r.service_tier = text(v, "service_tier");
    r.reasoning_context = text(v, "reasoning_context");
    r.attempt_ids = texts(v, "attempt_ids");
    return NativeValues::seal_response(std::move(r));
}
Json encode_response(Response const& r) {
    require(r.message.role == Role::assistant, "non-assistant response");
    return {{"message", encode_message(r.message)},
            {"finish_reason", name(r.finish_reason, Finish_names)},
            {"usage", encode_usage(r.usage)},
            {"provider_response_count", r.provider_response_count},
            {"provider_generation_id", r.provider_generation_id},
            {"returned_model", r.returned_model},
            {"actual_provider", r.actual_provider},
            {"service_tier", r.service_tier},
            {"reasoning_context", r.reasoning_context},
            {"attempt_ids", r.attempt_ids}};
}
} // namespace pal::native_v1::ir
