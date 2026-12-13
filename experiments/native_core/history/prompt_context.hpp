#pragma once
#include "message_series.hpp"
#include "visibility.hpp"
#include "submission.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "pal_native/json_values.hpp"
#include <openssl/evp.h>
#include <memory>
#include <bit>
#include <cstring>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <openssl/sha.h>
#include <array>
#include <limits>
#include <map>
#include <set>
#include <string_view>

namespace pal::native_v1::history::prompt_context {
constexpr std::string_view state_key = "prompt_context_state";
constexpr std::string_view context_kind = "pal_prompt_context";
constexpr std::string_view summary_key =
    "reference:memory.prompt.default:memory_current_summary:Conversation summary";
enum class Kind { state, event };
enum class SemanticSource : std::uint8_t { authored_json, canonical_text };

struct Candidate {
    Kind kind = Kind::state;
    std::string key;
    ir::Role role = ir::Role::developer;
    std::string title, coverage_kind, checklist_content;
    bool withdrawn = false, instruction = false;
    std::optional<std::uint64_t> source_revision;
    // These are newly authored bytes, not serialized native history. The
    // source digest preserves the existing portable canonical JSON spelling.
    std::string semantic, body, event_id, event_key;
    std::vector<ir::Part> body_parts;
    SemanticSource semantic_source = SemanticSource::authored_json;
};
struct Checklist {
    bool active = false;
    std::vector<std::string> remaining;
};
struct Request {
    std::string boundary, epoch;
    ir::Json stable = ir::Json::array();
    std::vector<Candidate> candidates;
    std::optional<Checklist> checklist;
};
struct Failure {
    std::string_view diagnostic;
};
template <class T> using Result = std::variant<T, Failure>;
struct Plan {
    ir::Json state;
    std::vector<ir::Message> additions;
};
struct Unchanged {};
using PlanResult = std::variant<Plan, Unchanged, Failure>;
inline ir::Json const& none() noexcept {
    static const ir::Json value;
    return value;
}
inline ir::Json const& field(ir::Json const& obj, std::string_view key) noexcept {
    if (!obj.is_object())
        return none();
    auto found = obj.find(key);
    return found == obj.end() ? none() : *found;
}
inline std::string text(ir::Json const& value) {
    return value.is_string() ? value.get<std::string>() : std::string{};
}
inline std::string text(ir::Json const& obj, std::string_view key) {
    return text(field(obj, key));
}
inline bool truth(ir::Json const& obj, std::string_view key) noexcept {
    return visibility::truthy(field(obj, key));
}
inline std::optional<std::uint64_t> number(ir::Json const& value) noexcept {
    if (value.is_number_unsigned())
        return value.get<std::uint64_t>();
    if (value.is_number_integer() && value.get<std::int64_t>() >= 0)
        return static_cast<std::uint64_t>(value.get<std::int64_t>());
    return {};
}
inline std::optional<std::uint64_t> number(ir::Json const& obj, std::string_view key) noexcept {
    return number(field(obj, key));
}
inline bool excludable(ir::Message const& message) noexcept {
    return message.semantic_kind == context_kind &&
           !message.owner.context.truthy(ir::ContextField::history_fact) &&
           message.instruction_scope != ir::Scope::next_user_message;
}
inline std::string escape(std::string_view title) {
    std::string out;
    out.reserve(title.size());
    for (char c : title) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&#x27;";
            break;
        default:
            out += c;
        }
    }
    return out;
}
using ::pal::native_v1::utf8::trim_extent;
inline std::string strip(std::string_view value) {
    auto [start, length] = trim_extent(value);
    return std::string(value.substr(start, length));
}
inline Result<std::string> digest(std::string_view semantic) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> value{};
    if (!SHA256(reinterpret_cast<unsigned char const*>(semantic.data()), semantic.size(),
                value.data()))
        return Failure{"context digest failed"};
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size() * 2);
    for (auto b : value) {
        out += hex[b >> 4];
        out += hex[b & 15];
    }
    return out;
}
inline std::string_view role_name(ir::Role role) noexcept {
    return role == ir::Role::user ? "user" : "developer";
}
// Ordinary context fragments carry canonical text parts directly. Reuse
// one EVP context for the plan and hash the exact portable JSON spelling
// without allocating or transporting a second copy of the body.
class TextSemanticDigest {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_{nullptr, EVP_MD_CTX_free};
    std::array<char, 4096> buffer_;
    std::size_t used_ = 0;
    bool valid_ = true;
    void flush() noexcept {
        if (valid_ && used_ && EVP_DigestUpdate(context_.get(), buffer_.data(), used_) != 1)
            valid_ = false;
        used_ = 0;
    }
    void write(std::string_view bytes) noexcept {
        if (!valid_ || bytes.empty())
            return;
        if (bytes.size() >= buffer_.size()) {
            flush();
            if (valid_ && EVP_DigestUpdate(context_.get(), bytes.data(), bytes.size()) != 1)
                valid_ = false;
            return;
        }
        if (bytes.size() > buffer_.size() - used_)
            flush();
        if (!valid_)
            return;
        std::memcpy(buffer_.data() + used_, bytes.data(), bytes.size());
        used_ += bytes.size();
    }
    static constexpr bool needs_escape(unsigned char c) noexcept {
        return c < 0x20 || c == '"' || c == '\\';
    }
    static std::size_t escaped_stop(std::string_view text, std::size_t cursor) noexcept {
        auto const end = cursor + std::min<std::size_t>(8, text.size() - cursor);
        while (cursor < end && !needs_escape(static_cast<unsigned char>(text[cursor])))
            ++cursor;
        if (cursor != end)
            return cursor;
#if defined(__SSE2__)
        while (text.size() - cursor >= 16) {
            auto v = _mm_loadu_si128(reinterpret_cast<__m128i const*>(text.data() + cursor));
            auto controls = _mm_cmpeq_epi8(_mm_min_epu8(v, _mm_set1_epi8(0x1f)), v);
            auto reserved =
                _mm_or_si128(controls, _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')),
                                                    _mm_cmpeq_epi8(v, _mm_set1_epi8('\\'))));
            auto mask = static_cast<unsigned>(_mm_movemask_epi8(reserved));
            if (mask)
                return cursor + std::countr_zero(mask);
            cursor += 16;
        }
#endif
        while (cursor < text.size() && !needs_escape(static_cast<unsigned char>(text[cursor])))
            ++cursor;
        return cursor;
    }
    void string(std::string_view text) noexcept {
        if (!ir::valid_utf8(text)) {
            valid_ = false;
            return;
        }
        write("\"");
        std::size_t cursor = 0;
        constexpr char hex[] = "0123456789abcdef";
        while (cursor < text.size()) {
            auto stop = escaped_stop(text, cursor);
            write(text.substr(cursor, stop - cursor));
            if (stop == text.size())
                break;
            unsigned char c = text[stop];
            switch (c) {
            case '\"':
                write("\\\"");
                break;
            case '\\':
                write("\\\\");
                break;
            case '\b':
                write("\\b");
                break;
            case '\f':
                write("\\f");
                break;
            case '\n':
                write("\\n");
                break;
            case '\r':
                write("\\r");
                break;
            case '\t':
                write("\\t");
                break;
            default: {
                char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
                write(std::string_view(escaped, sizeof(escaped)));
                break;
            }
            }
            cursor = stop + 1;
        }
        write("\"");
    }

  public:
    Result<std::string> hash(Candidate const& candidate) {
        if (!candidate.body.empty() || !candidate.semantic.empty())
            return Failure{"invalid native text context semantic"};
        if (!context_)
            context_.reset(EVP_MD_CTX_new());
        if (!context_ || EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1)
            return Failure{"context digest failed"};
        valid_ = true;
        used_ = 0;
        write(candidate.instruction ? "{\"instruction\": true, \"parts\": ["
                                    : "{\"instruction\": false, \"parts\": [");
        auto part = [&](std::string_view text) {
            write("{\"text\": ");
            string(text);
            write(", \"type\": \"text\"}");
        };
        if (candidate.body_parts.empty())
            part("");
        else {
            bool first = true;
            for (auto const& value : candidate.body_parts) {
                auto* text = std::get_if<ir::Text>(&value);
                if (!text || text->text.empty())
                    return Failure{"invalid native text context semantic"};
                if (!first)
                    write(", ");
                first = false;
                part(text->text);
            }
        }
        write("], \"role\": ");
        string(role_name(candidate.role));
        write(candidate.withdrawn ? ", \"withdrawn\": true}" : ", \"withdrawn\": false}");
        flush();
        std::array<unsigned char, SHA256_DIGEST_LENGTH> value{};
        unsigned size = 0;
        if (!valid_ || EVP_DigestFinal_ex(context_.get(), value.data(), &size) != 1 ||
            size != value.size())
            return Failure{"context digest failed"};
        constexpr char hex[] = "0123456789abcdef";
        std::string out;
        out.reserve(value.size() * 2);
        for (auto b : value) {
            out += hex[b >> 4];
            out += hex[b & 15];
        }
        return out;
    }
};

inline std::string withdrawal_semantic(ir::Role role, bool instruction) {
    return std::string("{\"instruction\": ") + (instruction ? "true" : "false") +
           ", \"parts\": [{\"text\": \"\", \"type\": \"text\"}], \"role\": \"" +
           std::string(role_name(role)) + "\", \"withdrawn\": true}";
}
// Tool output is arbitrary text. Match the portable raw_decode of the
// first object, including an allowed trailing annotation. Absence of an
// object is absence of evidence, not a failed publication.
inline ir::Json first_object(std::string_view content) {
    auto start = content.find('{');
    if (start == content.npos)
        return {};
    std::size_t depth = 0;
    bool in_string = false, escaped = false;
    for (auto i = start; i < content.size(); ++i) {
        char c = content[i];
        if (in_string) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                in_string = false;
        } else if (c == '"')
            in_string = true;
        else if (c == '{' || c == '[') {
            if (++depth > 256)
                return {};
        } else if (c == '}' || c == ']') {
            if (--depth == 0) {
                // This is noncanonical tool text, not the strict resident IR
                // ingress. Python raw_decode permits duplicate object keys (last
                // wins); keep that evidence rule, within explicit size/depth limits.
                if (i - start + 1 > 128 * 1024 * 1024)
                    return {};
                auto parsed = ir::Json::parse(content.begin() + start, content.begin() + i + 1,
                                              nullptr, false);
                return parsed.is_object() ? std::move(parsed) : ir::Json{};
            }
        }
    }
    return {};
}
inline bool checklist_tool(std::string_view name) noexcept {
    constexpr std::array<std::string_view, 8> tools{
        "upsert_checklist", "op_checklist_upsert", "complete_checklist_step", "op_checklist_check",
        "read_checklist",   "op_checklist_show",   "close_checklist",         "op_checklist_clear"};
    return std::find(tools.begin(), tools.end(), name) != tools.end();
}
inline std::vector<std::size_t> checklist_positions(visibility::Facts const& facts) {
    std::vector<std::size_t> out;
    for (auto const& position : facts.tool_names)
        if (checklist_tool(position.name))
            out.push_back(position.position);
    for (auto const& position : facts.history_facts)
        if (position.name == "checklist")
            out.push_back(position.position);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
struct ActiveIndex {
    std::vector<std::string> visible_ids;
    std::vector<std::size_t> checklist;
    [[nodiscard]] bool contains(std::string const& id) const {
        return std::binary_search(visible_ids.begin(), visible_ids.end(), id);
    }
};
inline ActiveIndex active_index(visibility::Facts const& visible) {
    ActiveIndex result;
    result.visible_ids.reserve(visible.messages.size());
    for (auto const& record : visible.messages)
        result.visible_ids.push_back(record.id);
    std::sort(result.visible_ids.begin(), result.visible_ids.end());
    result.checklist = checklist_positions(visible);
    return result;
}
inline std::optional<std::vector<std::string>> remaining_plan(ir::Json const& plan) {
    if (!plan.is_array())
        return {};
    std::vector<std::string> remaining;
    for (auto const& item : plan) {
        auto const& step = field(item, "step");
        if (!step.is_string())
            return {};
        if (field(item, "status") != "completed")
            remaining.push_back(strip(step.get_ref<std::string const&>()));
    }
    return remaining;
}
inline bool counts_match(ir::Json const& data, std::size_t size) noexcept {
    auto const& total = field(data, "total");
    auto const& done = field(data, "done");
    if (!total.is_number_integer() || !done.is_number_integer())
        return false;
    auto t = number(total), d = number(done);
    auto magnitude = [](ir::Json const& negative) {
        return std::uint64_t{0} - static_cast<std::uint64_t>(negative.get<std::int64_t>());
    };
    if (t && d)
        return *t >= *d && *t - *d == size;
    if (!t && d)
        return false;
    if (!t && !d) {
        auto tn = magnitude(total), dn = magnitude(done);
        return dn >= tn && dn - tn == size;
    }
    auto dn = magnitude(done);
    return *t <= std::numeric_limits<std::uint64_t>::max() - dn && *t + dn == size;
}
struct ChecklistView {
    std::map<std::string, ir::Json, std::less<>> calls;
    std::optional<std::vector<std::string>> remaining;
    std::optional<bool> active;
    bool reminder_seen = false;
    void closed() {
        remaining = std::vector<std::string>{};
        active = false;
    }
    void unknown() {
        remaining.reset();
        active.reset();
    }
    void observe(ir::Message const& message, std::string_view turn_id) {
        if (message.semantic_kind == context_kind &&
            message.owner.context.text(ir::ContextField::history_fact) == "checklist") {
            reminder_seen |= message.owner.context.text(ir::ContextField::scope_turn) == turn_id;
            auto const& context = message.owner.context;
            active = context.truthy(ir::ContextField::checklist_active);
            if (context.contains(ir::ContextField::remaining))
                remaining = context.strings(ir::ContextField::remaining);
            else if (!*active)
                remaining = std::vector<std::string>{};
            else if (remaining &&
                     context.number(ir::ContextField::remaining_count) != remaining->size())
                remaining.reset();
        }
        for (auto const& part : message.parts) {
            if (auto* call = std::get_if<ir::ToolCall>(&part)) {
                if (checklist_tool(call->name))
                    calls[call->call_id] = field(call->arguments, "plan");
                continue;
            }
            auto* result = std::get_if<ir::ToolResult>(&part);
            if (!result || !result->ok || !checklist_tool(result->name))
                continue;
            auto data = first_object(result->content);
            auto const& name = result->name;
            if (name == "close_checklist" || name == "op_checklist_clear") {
                if (data.contains("cleared"))
                    closed();
                else
                    unknown();
            } else if (name == "read_checklist" || name == "op_checklist_show") {
                if (field(data, "active") == false || result->content == "No active checklist.")
                    closed();
                else {
                    remaining = remaining_plan(field(data, "plan"));
                    active = remaining ? std::optional<bool>{!remaining->empty()} : std::nullopt;
                }
            } else if (name == "upsert_checklist" || name == "op_checklist_upsert") {
                auto call = calls.find(result->call_id);
                remaining = call != calls.end() && data.contains("active")
                                ? remaining_plan(call->second)
                                : std::nullopt;
                active = data.contains("active") ? std::optional<bool>{truth(data, "active")}
                                                 : std::nullopt;
                if (active == false)
                    remaining = std::vector<std::string>{};
                else if (remaining && !counts_match(data, remaining->size()))
                    remaining.reset();
            } else if (field(data, "cleared") == true)
                closed();
            else if (data.contains("step") && field(data, "done").is_number_integer() &&
                     field(data, "total").is_number_integer()) {
                active = true;
                if (remaining) {
                    std::erase_if(*remaining, [&](std::string const& step) {
                        return field(data, "step") == step;
                    });
                    if (!counts_match(data, remaining->size()))
                        remaining.reset();
                }
            } else
                unknown();
        }
    }
};
inline std::string coverage(MessageSeries const& active, Candidate const& item) {
    for (auto message = active->rbegin(); message != active->rend(); ++message)
        for (auto const& part : message->parts) {
            auto* result = std::get_if<ir::ToolResult>(&part);
            if (!result)
                continue;
            auto data = first_object(result->content);
            auto const& echo = field(data, "echo");
            if (!echo.is_object() || field(echo, "tag") != "checklist")
                continue;
            if (item.withdrawn) {
                auto const& payload = field(echo, "payload");
                return payload.contains("active") && !truth(payload, "active") ? message->message_id
                                                                               : std::string{};
            }
            auto markdown = text(echo, "markdown");
            return !markdown.empty() && item.checklist_content.find(markdown) != std::string::npos
                       ? message->message_id
                       : std::string{};
        }
    return {};
}
inline Result<std::string> next_id(ir::Json& state, std::string_view turn_id) {
    auto sequence = state.contains("delivery_sequence") ? number(state, "delivery_sequence")
                                                        : std::optional<std::uint64_t>{0};
    if (!sequence || *sequence == std::numeric_limits<std::uint64_t>::max())
        return Failure{"invalid or exhausted context delivery sequence"};
    state["delivery_sequence"] = ++*sequence;
    return "prompt-context:" + std::string(turn_id) + ":" + std::to_string(*sequence);
}
inline Result<ir::Message> render(Candidate& item, std::string const& title, bool previous,
                                  std::string id) {
    ir::Message message;
    if (!item.body.empty()) {
        auto parsed = ir::parse_json(item.body);
        if (auto* error = std::get_if<ir::Error>(&parsed))
            return Failure{error->diagnostic};
        auto decoded = ir::decode_message(std::get<ir::Json>(std::move(parsed)));
        if (auto* error = std::get_if<ir::Error>(&decoded))
            return Failure{error->diagnostic};
        message = std::get<ir::Message>(std::move(decoded));
    } else {
        message.role = item.role;
        message.parts = std::move(item.body_parts);
    }
    if (message.role != ir::Role::user && message.role != ir::Role::developer)
        return Failure{"invalid prompt context role"};
    std::string header = "<pal_context name=\"" + escape(title) + "\">\n";
    if (item.withdrawn)
        header += "The earlier context under this heading no longer applies.\n";
    else if (previous)
        header += "Use this context in place of earlier content under this heading.\n";
    if (item.instruction)
        header += "<pal_defaults>\n";
    message.parts.reserve(message.parts.size() + 2);
    message.parts.insert(message.parts.begin(), ir::Text{std::move(header)});
    message.parts.emplace_back(
        ir::Text{item.instruction ? "\n</pal_defaults>\n</pal_context>" : "\n</pal_context>"});
    message.message_id = std::move(id);
    message.semantic_kind = std::string(context_kind);
    message.prompt_region = ir::Region::active_history;
    return message;
}
inline bool valid_source(ir::Json const& source) noexcept {
    auto revision = number(source, "revision");
    auto const& role = field(source, "role");
    return source.is_object() && field(source, "digest").is_string() && revision && *revision > 0 &&
           (role == "user" || role == "developer") &&
           (!source.contains("title") || field(source, "title").is_string() ||
            field(source, "title").is_null()) &&
           (!source.contains("message_id") || field(source, "message_id").is_string());
}
inline bool valid_sources(ir::Json const& sources) noexcept {
    return sources.is_object() && std::all_of(sources.begin(), sources.end(), valid_source);
}
// This is a pure candidate calculation. The native history owner performs
// the existing generated publication transaction only after the plan is
// validated; no state/index is modified here.
template <class ObserveSettled>
PlanResult prepare(std::string_view turn_id, ir::Json const& old_metadata,
                   MessageSeries const& active, ActiveIndex const& visible, Request input,
                   ir::Json const* pinned_stable, ir::Json const* pinned_sources,
                   ObserveSettled observe_settled) {
    auto const& previous = field(old_metadata, state_key);
    // In the same admitted epoch the planner can only edit the surrounding
    // ledger. Keep the stable slot in its original JSON order for publication.
    bool retain_stable = pinned_stable && !input.epoch.empty() &&
                         field(previous, "preamble_epoch") == input.epoch &&
                         field(previous, "stable").is_array();
    ir::Json state;
    if (retain_stable) {
        state = ir::Json::object();
        for (auto it = previous.begin(); it != previous.end(); ++it) {
            if (it.key() == "stable")
                state[it.key()] = ir::Json::array();
            else
                state[it.key()] = it.value();
        }
    } else
        state = previous;
    if (!visibility::truthy(state))
        state = {{"version", 1},
                 {"stable", input.stable},
                 {"sources", ir::Json::object()},
                 {"events", ir::Json::object()}};
    if (!state.is_object() || field(state, "version") != 1)
        return Failure{"unsupported prompt context state version"};
    if (!valid_sources(field(state, "sources")) || !field(state, "events").is_object() ||
        !field(state, "stable").is_array() ||
        (state.contains("preamble_sources") && !valid_sources(field(state, "preamble_sources"))))
        return Failure{"invalid prompt context source ledger"};
    auto previous_epoch = text(state, "preamble_epoch");
    bool new_epoch = !input.epoch.empty() && previous_epoch != input.epoch;
    bool rebuild = (state.contains("boundary") && field(state, "boundary") != input.boundary) ||
                   (new_epoch && !previous_epoch.empty());
    state["boundary"] = input.boundary;
    if (rebuild)
        state.erase("date_pin");
    if (new_epoch) {
        // On the first upgrade the existing unmarked canonical preamble wins
        // for the same continuity boundary, unless the epoch already has a pin.
        if (pinned_stable)
            state["stable"] = *pinned_stable;
        else if (!previous_epoch.empty() || !field(old_metadata, state_key).contains("stable") ||
                 field(field(old_metadata, state_key), "boundary") != input.boundary)
            state["stable"] = input.stable;
        state["preamble_epoch"] = input.epoch;
        state["preamble_sources"] = pinned_sources ? *pinned_sources : ir::Json::object();
        if (pinned_sources) {
            auto& sources = state["sources"];
            for (auto it = sources.begin(); it != sources.end();)
                if (truth(*it, "instruction"))
                    it = sources.erase(it);
                else
                    ++it;
            for (auto it = pinned_sources->begin(); it != pinned_sources->end(); ++it)
                sources[it.key()] = *it;
        }
    } else if (input.epoch.empty() && rebuild)
        state["stable"] = input.stable;
    auto sources = std::move(state["sources"]);
    if (!input.epoch.empty()) {
        for (auto it = sources.begin(); it != sources.end();)
            if (it.key().starts_with("instruction:") &&
                it.key().find(":persona:") != std::string::npos)
                it = sources.erase(it);
            else
                ++it;
    }
    sources.erase(std::string(summary_key));
    std::set<std::string, std::less<>> keys;
    std::vector<Candidate> ordered, events;
    ordered.reserve(input.candidates.size() + sources.size());
    for (auto& item : input.candidates) {
        if (item.role != ir::Role::user && item.role != ir::Role::developer)
            return Failure{"invalid prompt context role"};
        if ((item.semantic_source == SemanticSource::authored_json && item.semantic.empty()) ||
            (item.semantic_source == SemanticSource::canonical_text &&
             (!item.semantic.empty() || !item.body.empty())) ||
            (item.semantic_source != SemanticSource::authored_json &&
             item.semantic_source != SemanticSource::canonical_text) ||
            (item.kind == Kind::event && item.event_key.empty()))
            return Failure{"invalid authored context identity"};
        if (item.kind != Kind::state && item.kind != Kind::event)
            return Failure{"unknown prompt context kind"};
        if (item.kind == Kind::event)
            events.push_back(std::move(item));
        else {
            if (!keys.insert(item.key).second)
                return Failure{"duplicate prompt context state key"};
            ordered.push_back(std::move(item));
        }
    }
    for (auto const& item : events)
        if (sources.contains(item.key) || keys.contains(item.key))
            return Failure{"context source cannot change from state to event within a turn"};
    for (auto it = sources.begin(); it != sources.end(); ++it) {
        if (keys.contains(it.key()) || truth(*it, "withdrawn"))
            continue;
        Candidate item;
        item.key = it.key();
        item.role = field(*it, "role") == "user" ? ir::Role::user : ir::Role::developer;
        item.title = text(*it, "title");
        item.instruction = truth(*it, "instruction");
        item.withdrawn = true;
        item.coverage_kind = text(*it, "coverage_kind");
        item.semantic = withdrawal_semantic(item.role, item.instruction);
        ordered.push_back(std::move(item));
    }
    for (auto& item : events)
        ordered.push_back(std::move(item));
    Plan plan;
    plan.additions.reserve(ordered.size() + bool(input.checklist));
    TextSemanticDigest text_digest;
    for (auto& item : ordered) {
        auto computed = item.semantic_source == SemanticSource::canonical_text
                            ? text_digest.hash(item)
                            : digest(item.semantic);
        if (auto* error = std::get_if<Failure>(&computed))
            return *error;
        auto hash = std::get<std::string>(std::move(computed));
        std::uint64_t revision = 1;
        ir::Json previous;
        bool changed = true;
        std::string title;
        if (item.kind == Kind::event) {
            auto& event_state = state["events"];
            if (event_state.contains(item.event_key)) {
                if (event_state[item.event_key] != hash)
                    return Failure{"context event identity reused with different content"};
                continue;
            }
            event_state[item.event_key] = hash;
            title = item.title;
        } else {
            previous = field(sources, item.key);
            auto prior = !previous.is_null();
            changed = !prior || field(previous, "digest") != hash;
            auto old_revision = number(previous, "revision").value_or(0);
            if (item.source_revision) {
                revision = *item.source_revision;
                if (!revision)
                    return Failure{"source revision must be a positive integer"};
                if (prior && (revision < old_revision || (changed && revision == old_revision)))
                    return Failure{"source revision does not advance changed content"};
                changed |= !prior || revision != old_revision;
            } else {
                if (changed && old_revision == std::numeric_limits<std::uint64_t>::max())
                    return Failure{"source revision exhausted"};
                revision = old_revision + changed;
            }
            title = strip(truth(previous, "title") ? text(previous, "title") : item.title);
            if (!truth(previous, "title")) {
                auto base = title.empty() ? std::string("Context") : title;
                title = base;
                std::set<std::string, std::less<>> used;
                for (auto const& source : sources)
                    if (field(source, "title").is_string())
                        used.insert(text(source, "title"));
                for (std::size_t suffix = 2; used.contains(title); ++suffix)
                    title = base + " (" + std::to_string(suffix) + ")";
                if (prior) {
                    previous["title"] = title;
                    sources[item.key]["title"] = title;
                }
            }
            auto const& baseline = field(field(state, "preamble_sources"), item.key);
            bool can_use_prefix =
                input.epoch.empty() || !pinned_sources || field(baseline, "digest") == hash;
            if (item.instruction && can_use_prefix &&
                (rebuild || (!prior && !truth(state, "initialized")))) {
                sources[item.key] = {
                    {"digest", hash},      {"revision", revision}, {"role", role_name(item.role)},
                    {"instruction", true}, {"prefix", true},       {"withdrawn", item.withdrawn},
                    {"title", title}};
                continue;
            }
            if (!changed &&
                (truth(previous, "prefix") || visible.contains(text(previous, "message_id"))))
                continue;
            if (item.coverage_kind == "checklist") {
                auto covered = coverage(active, item);
                if (!covered.empty()) {
                    sources[item.key] = {{"digest", hash},
                                         {"revision", revision},
                                         {"message_id", covered},
                                         {"role", role_name(item.role)},
                                         {"withdrawn", item.withdrawn},
                                         {"coverage_kind", "checklist"},
                                         {"title", title}};
                    continue;
                }
            }
        }
        auto identity = next_id(state, turn_id);
        if (auto* error = std::get_if<Failure>(&identity))
            return *error;
        auto id = std::get<std::string>(std::move(identity));
        auto rendered = render(item, title, !previous.is_null(), id);
        if (auto* error = std::get_if<Failure>(&rendered))
            return *error;
        auto message = std::get<ir::Message>(std::move(rendered));
        std::string_view action = item.withdrawn                    ? "withdraw"
                                  : item.kind == Kind::event        ? "occurred"
                                  : !previous.is_null() && !changed ? "restore"
                                                                    : "replace";
        message.owner.context.fields = {
            {ir::ContextField::authored, true},
            {ir::ContextField::scope_turn, std::string(turn_id)},
            {ir::ContextField::key, item.key},
            {ir::ContextField::kind, std::string(item.kind == Kind::event ? "event" : "state")},
            {ir::ContextField::source_revision, revision},
            {ir::ContextField::withdrawn, item.withdrawn},
            {ir::ContextField::title, title},
            {ir::ContextField::action, std::string(action)}};
        if (item.kind == Kind::event)
            message.owner.context.fields.push_back({ir::ContextField::event_id, item.event_id});
        if (!previous.is_null())
            message.owner.context.fields.push_back(
                {ir::ContextField::replaces_revision,
                 ir::import_context_value(ir::ContextField::replaces_revision,
                                          field(previous, "revision"))});
        plan.additions.push_back(std::move(message));
        if (item.kind == Kind::state)
            sources[item.key] = {{"digest", hash},
                                 {"revision", revision},
                                 {"message_id", id},
                                 {"role", role_name(item.role)},
                                 {"withdrawn", item.withdrawn},
                                 {"instruction", item.instruction},
                                 {"coverage_kind", item.coverage_kind},
                                 {"title", title}};
    }
    std::set<std::string, std::less<>> excluded;
    if (state.contains("excluded")) {
        auto const& values = field(state, "excluded");
        if (!values.is_array())
            return Failure{"invalid excluded context identities"};
        for (auto const& value : values) {
            if (!value.is_string())
                return Failure{"invalid excluded context identity"};
            excluded.insert(value.get<std::string>());
        }
    }
    if (rebuild) {
        std::set<std::string, std::less<>> retained;
        for (auto const& source : sources)
            if (!truth(source, "withdrawn") && !truth(source, "instruction") &&
                field(source, "message_id").is_string())
                retained.insert(text(source, "message_id"));
        for (auto const& message : plan.additions)
            if (message.owner.context.text(ir::ContextField::kind) == "event")
                retained.insert(message.message_id);
        auto exclude = [&](ir::Message const& message) {
            if (excludable(message) && !retained.contains(message.message_id))
                excluded.insert(message.message_id);
        };
        for (auto const& message : *active)
            exclude(message);
        for (auto const& message : plan.additions)
            exclude(message);
        state["excluded"] = excluded;
    }
    if (input.checklist) {
        ChecklistView view;
        auto observed = observe_settled(view);
        if (observed)
            return *observed;
        for (auto position : visible.checklist) {
            auto const& message = (*active)[position];
            if (!excluded.contains(message.message_id))
                view.observe(message, turn_id);
        }
        auto fact = [&](std::string value,
                        std::vector<ir::ContextEntry> details) -> std::optional<Failure> {
            auto identity = next_id(state, turn_id);
            if (auto* error = std::get_if<Failure>(&identity))
                return *error;
            ir::Message message;
            message.role = ir::Role::user;
            message.parts.emplace_back(ir::Text{"Pal runtime: " + std::move(value)});
            message.message_id = std::get<std::string>(std::move(identity));
            message.semantic_kind = std::string(context_kind);
            message.prompt_region = ir::Region::active_history;
            message.owner.context.fields = {
                {ir::ContextField::authored, true},
                {ir::ContextField::history_fact, std::string("checklist")},
                {ir::ContextField::scope_turn, std::string(turn_id)},
                {ir::ContextField::kind, std::string("fact")}};
            for (auto& entry : details)
                message.owner.context.fields.push_back(std::move(entry));
            plan.additions.push_back(std::move(message));
            return {};
        };
        auto const& checklist = *input.checklist;
        if (!checklist.active && view.active == true) {
            if (auto error = fact("Checklist closed.",
                                  {{ir::ContextField::checklist_active, false},
                                   {ir::ContextField::remaining, std::vector<std::string>{}}}))
                return *error;
        } else if (checklist.active) {
            auto count = checklist.remaining.size();
            auto reminder = "Checklist: " + std::to_string(count) + " unfinished steps.";
            if (view.remaining != checklist.remaining) {
                reminder += '\n';
                for (std::size_t i = 0; i < count; ++i) {
                    if (i)
                        reminder += '\n';
                    reminder += "- " + checklist.remaining[i];
                }
                if (auto error = fact(
                        std::move(reminder),
                        {{ir::ContextField::checklist_active, true},
                         {ir::ContextField::remaining, checklist.remaining},
                         {ir::ContextField::remaining_count, static_cast<std::uint64_t>(count)}}))
                    return *error;
            } else if (!view.reminder_seen && !truth(state, "initialized")) {
                if (auto error = fact(
                        std::move(reminder),
                        {{ir::ContextField::checklist_active, true},
                         {ir::ContextField::remaining_count, static_cast<std::uint64_t>(count)}}))
                    return *error;
            }
        }
    }
    if (new_epoch && !pinned_sources) {
        ir::Json baseline = ir::Json::object();
        for (auto it = sources.begin(); it != sources.end(); ++it)
            if (truth(*it, "instruction") && truth(*it, "prefix") && !truth(*it, "withdrawn"))
                baseline[it.key()] = *it;
        state["preamble_sources"] = std::move(baseline);
    }
    state["sources"] = std::move(sources);
    state["initialized"] = true;
    if (retain_stable) {
        if (plan.additions.empty() && state.size() == previous.size()) {
            bool same = true;
            for (auto it = state.begin(); it != state.end() && same; ++it) {
                auto old = previous.find(it.key());
                same = old != previous.end() &&
                       (it.key() == "stable" || submission_detail::json_equal(it.value(), *old));
            }
            if (same)
                return Unchanged{};
        }
        state["stable"] = previous.at("stable");
    }
    plan.state = std::move(state);
    return plan;
}
}
