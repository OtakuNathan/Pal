#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/interop/octets/character.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
inline ir::Json const* none() noexcept {
    static const ir::Json value;
    return &value;
}
inline ir::Json const* field(ir::Json const* obj, std::string_view key) noexcept {
    if (!obj->is_object())
        return none();
    auto found = obj->find(key);
    return found == obj->end() ? none() : &*found;
}
inline std::string text(ir::Json const* value) {
    return value->is_string() ? value->get<std::string>() : std::string{};
}
inline std::string text(ir::Json const* obj, std::string_view key) {
    return text(field(obj, key));
}
inline bool truth(ir::Json const* obj, std::string_view key) noexcept {
    return visibility::truthy(field(obj, key));
}
inline std::optional<std::uint64_t> number(ir::Json const* value) noexcept {
    if (value->is_number_unsigned())
        return value->get<std::uint64_t>();
    if (value->is_number_integer() && value->get<std::int64_t>() >= 0)
        return static_cast<std::uint64_t>(value->get<std::int64_t>());
    return {};
}
inline std::optional<std::uint64_t> number(ir::Json const* obj, std::string_view key) noexcept {
    return number(field(obj, key));
}
inline bool excludable(ir::Message const* message) noexcept {
    return message->semantic_kind == context_kind &&
           !message->owner.context.truthy(ir::ContextField::history_fact) &&
           message->instruction_scope != ir::Scope::next_user_message;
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
    if (!SHA256(interop::octets(semantic.data()), semantic.size(), value.data()))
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
            __m128i v;
            std::memcpy(&v, text.substr(cursor, 16).data(), sizeof(v));
            auto controls = _mm_cmpeq_epi8(_mm_min_epu8(v, _mm_set1_epi8(0x1f)), v);
            auto reserved =
                _mm_or_si128(controls, _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')),
                                                    _mm_cmpeq_epi8(v, _mm_set1_epi8('\\'))));
            auto mask = static_cast<unsigned>(_mm_movemask_epi8(reserved));
            if (mask)
                return cursor + static_cast<std::size_t>(std::countr_zero(mask));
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
            auto c = static_cast<unsigned char>(text[stop]);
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
    Result<std::string> hash(Candidate const* candidate) {
        if (!candidate->body.empty() || !candidate->semantic.empty())
            return Failure{"invalid native text context semantic"};
        if (!context_)
            context_.reset(EVP_MD_CTX_new());
        if (!context_ || EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1)
            return Failure{"context digest failed"};
        valid_ = true;
        used_ = 0;
        write(candidate->instruction ? "{\"instruction\": true, \"parts\": ["
                                     : "{\"instruction\": false, \"parts\": [");
        auto part = [this](std::string_view text) {
            write("{\"text\": ");
            string(text);
            write(", \"type\": \"text\"}");
        };
        if (candidate->body_parts.empty())
            part("");
        else {
            bool first = true;
            for (auto value = candidate->body_parts.begin(); value != candidate->body_parts.end();
                 ++value) {
                auto* text = std::get_if<ir::Text>(&*value);
                if (!text || text->text.empty())
                    return Failure{"invalid native text context semantic"};
                if (!first)
                    write(", ");
                first = false;
                part(text->text);
            }
        }
        write("], \"role\": ");
        string(role_name(candidate->role));
        write(candidate->withdrawn ? ", \"withdrawn\": true}" : ", \"withdrawn\": false}");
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
                return parsed.is_object() ? transfer::move(parsed) : ir::Json{};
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
inline std::vector<std::size_t> checklist_positions(visibility::Facts const* facts) {
    std::vector<std::size_t> out;
    for (auto position = facts->tool_names.cbegin(); position != facts->tool_names.cend();
         ++position)
        if (checklist_tool(position->name))
            out.push_back(position->position);
    for (auto position = facts->history_facts.cbegin(); position != facts->history_facts.cend();
         ++position)
        if (position->name == "checklist")
            out.push_back(position->position);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
struct ActiveIndex {
    std::vector<std::string> visible_ids;
    std::vector<std::size_t> checklist;
    [[nodiscard]] bool contains(std::string_view id) const {
        return std::binary_search(visible_ids.begin(), visible_ids.end(), id);
    }
};
inline ActiveIndex active_index(visibility::Facts const* visible) {
    ActiveIndex result{{}, checklist_positions(visible)};
    result.visible_ids.reserve(visible->messages.size());
    for (auto record = visible->messages.cbegin(); record != visible->messages.cend(); ++record)
        result.visible_ids.push_back(record->id);
    std::sort(result.visible_ids.begin(), result.visible_ids.end());

    return result;
}
inline std::optional<std::vector<std::string>> remaining_plan(ir::Json const* plan) {
    if (!plan->is_array())
        return {};
    std::vector<std::string> remaining;
    for (auto item = (*plan).cbegin(); item != (*plan).cend(); ++item) {
        auto const* step = field(&*item, "step");
        if (!step->is_string())
            return {};
        if (*field(&*item, "status") != "completed")
            remaining.push_back(strip(step->get_ref<std::string const&>()));
    }
    return remaining;
}
inline bool counts_match(ir::Json const* data, std::size_t size) noexcept {
    auto const* total = field(data, "total");
    auto const* done = field(data, "done");
    if (!total->is_number_integer() || !done->is_number_integer())
        return false;
    auto t = number(total), d = number(done);
    auto magnitude = [](ir::Json const* negative) {
        return std::uint64_t{0} - static_cast<std::uint64_t>(negative->get<std::int64_t>());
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
    void restore(ChecklistView const* frozen) {
        calls.clear();
        calls.insert(frozen->calls.begin(), frozen->calls.end());
        update_remaining(frozen->remaining);
        if (frozen->active)
            active.emplace(*frozen->active);
        else
            active.reset();
        reminder_seen = frozen->reminder_seen;
    }
    void update_remaining(std::optional<std::vector<std::string>> next) {
        if (next)
            remaining.emplace(*transfer::move(next));
        else
            remaining.reset();
    }
    void closed() {
        remaining.emplace(std::vector<std::string>{});
        active.emplace(false);
    }
    void unknown() {
        remaining.reset();
        active.reset();
    }
    void observe(ir::Message const* message, std::string_view turn_id) {
        if (message->semantic_kind == context_kind &&
            message->owner.context.text(ir::ContextField::history_fact) == "checklist") {
            reminder_seen |= message->owner.context.text(ir::ContextField::scope_turn) == turn_id;
            auto const* context = &message->owner.context;
            active.emplace(context->truthy(ir::ContextField::checklist_active));
            if (context->contains(ir::ContextField::remaining))
                update_remaining(context->strings(ir::ContextField::remaining));
            else if (!*active)
                remaining.emplace(std::vector<std::string>{});
            else if (remaining &&
                     context->number(ir::ContextField::remaining_count) != remaining->size())
                remaining.reset();
        }
        for (auto part = message->parts.begin(); part != message->parts.end(); ++part) {
            if (auto* call = std::get_if<ir::ToolCall>(&*part)) {
                if (checklist_tool(call->name))
                    wire_json::replace(&calls[call->call_id], *field(&call->arguments, "plan"));
                continue;
            }
            auto* result = std::get_if<ir::ToolResult>(&*part);
            if (!result || !result->ok || !checklist_tool(result->name))
                continue;
            auto data = first_object(result->content);
            auto const* name = &result->name;
            if (*name == "close_checklist" || *name == "op_checklist_clear") {
                if (data.contains("cleared"))
                    closed();
                else
                    unknown();
            } else if (*name == "read_checklist" || *name == "op_checklist_show") {
                if (*field(&data, "active") == false || result->content == "No active checklist.")
                    closed();
                else {
                    update_remaining(remaining_plan(field(&data, "plan")));
                    if (remaining)
                        active.emplace(!remaining->empty());
                    else
                        active.reset();
                }
            } else if (*name == "upsert_checklist" || *name == "op_checklist_upsert") {
                auto call = calls.find(result->call_id);
                update_remaining(call != calls.end() && data.contains("active")
                                     ? remaining_plan(&call->second)
                                     : std::nullopt);
                if (data.contains("active"))
                    active.emplace(truth(&data, "active"));
                else
                    active.reset();
                if (active == false)
                    remaining.emplace(std::vector<std::string>{});
                else if (remaining && !counts_match(&data, remaining->size()))
                    remaining.reset();
            } else if (*field(&data, "cleared") == true)
                closed();
            else if (data.contains("step") && field(&data, "done")->is_number_integer() &&
                     field(&data, "total")->is_number_integer()) {
                active.emplace(true);
                if (remaining) {
                    auto const* step = field(&data, "step");
                    if (step->is_string())
                        std::erase(*remaining, step->get_ref<std::string const&>());
                    if (!counts_match(&data, remaining->size()))
                        remaining.reset();
                }
            } else
                unknown();
        }
    }
};
inline std::string coverage(MessageSeries const* active, Candidate const* item) {
    for (auto const* message : std::views::reverse(**active))
        for (auto part = message->parts.begin(); part != message->parts.end(); ++part) {
            auto* result = std::get_if<ir::ToolResult>(&*part);
            if (!result)
                continue;
            auto data = first_object(result->content);
            auto const* echo = field(&data, "echo");
            if (!echo->is_object() || *field(echo, "tag") != "checklist")
                continue;
            if (item->withdrawn) {
                auto const* payload = field(echo, "payload");
                return payload->contains("active") && !truth(payload, "active")
                           ? message->message_id
                           : std::string{};
            }
            auto markdown = text(echo, "markdown");
            return !markdown.empty() && item->checklist_content.find(markdown) != std::string::npos
                       ? message->message_id
                       : std::string{};
        }
    return {};
}
inline Result<std::string> next_id(ir::Json* state, std::string_view turn_id) {
    auto sequence = state->contains("delivery_sequence") ? number(state, "delivery_sequence")
                                                         : std::optional<std::uint64_t>{0};
    if (!sequence || *sequence == std::numeric_limits<std::uint64_t>::max())
        return Failure{"invalid or exhausted context delivery sequence"};
    ++*sequence;
    wire_json::put(state, "delivery_sequence", *sequence);
    return "prompt-context:" + std::string(turn_id) + ":" + std::to_string(*sequence);
}
inline Result<ir::Message> render(Candidate* item, std::string_view title, bool previous,
                                  std::string id) {
    auto body = [item]() -> Result<ir::Message> {
        if (item->body.empty())
            return ir::Message{item->role, std::exchange(item->body_parts, {})};
        auto parsed = ir::parse_json(item->body);
        if (std::holds_alternative<ir::Error>(parsed))
            return Failure{std::get<ir::Error>(transfer::move(parsed)).diagnostic};
        auto decoded = ir::decode_message(std::get<ir::Json>(transfer::move(parsed)));
        if (std::holds_alternative<ir::Error>(decoded))
            return Failure{std::get<ir::Error>(transfer::move(decoded)).diagnostic};
        return std::get<ir::Message>(transfer::move(decoded));
    }();
    if (std::holds_alternative<Failure>(body))
        return std::get<Failure>(transfer::move(body));
    auto message = std::get<ir::Message>(transfer::move(body));
    if (message.role != ir::Role::user && message.role != ir::Role::developer)
        return Failure{"invalid prompt context role"};
    std::string header = "<pal_context name=\"" + escape(title) + "\">\n";
    if (item->withdrawn)
        header += "The earlier context under this heading no longer applies.\n";
    else if (previous)
        header += "Use this context in place of earlier content under this heading.\n";
    if (item->instruction)
        header += "<pal_defaults>\n";
    message.parts.reserve(message.parts.size() + 2);
    message.parts.insert(message.parts.begin(), ir::Text{transfer::move(header)});
    message.parts.emplace_back(
        ir::Text{item->instruction ? "\n</pal_defaults>\n</pal_context>" : "\n</pal_context>"});
    message.message_id.assign(transfer::move(id));
    message.semantic_kind.assign(std::string(context_kind));
    message.prompt_region = ir::Region::active_history;
    return message;
}
inline bool valid_source(ir::Json const* source) noexcept {
    auto revision = number(source, "revision");
    auto const* role = field(source, "role");
    return source->is_object() && field(source, "digest")->is_string() && revision &&
           *revision > 0 && (*role == "user" || *role == "developer") &&
           (!source->contains("title") || field(source, "title")->is_string() ||
            field(source, "title")->is_null()) &&
           (!source->contains("message_id") || field(source, "message_id")->is_string());
}
inline bool valid_sources(ir::Json const* sources) noexcept {
    if (!sources->is_object())
        return false;
    for (auto it = sources->begin(); it != sources->end(); ++it)
        if (!valid_source(&*it))
            return false;
    return true;
}
// This is a pure candidate calculation. The native history owner performs
// the existing generated publication transaction only after the plan is
// validated; no state/index is modified here.
// One scratch owner for the duration of a planning transaction. Only
// the resulting state and authored messages leave this scope.
class PlanBuilder {
    ir::Json state;
    std::vector<Candidate> ordered;
    ChecklistView view;
    Plan plan;

  public:
    template <class ObserveSettled>
    PlanResult prepare(std::string_view turn_id, ir::Json const* old_metadata, MessageSeries active,
                       ActiveIndex const* visible, Request input, ir::Json const* pinned_stable,
                       ir::Json const* pinned_sources, ObserveSettled observe_settled) && {
        auto const* previous = field(old_metadata, state_key);
        // In the same admitted epoch the planner can only edit the surrounding
        // ledger. Keep the stable slot in its original JSON order for publication.
        bool retain_stable = pinned_stable && !input.epoch.empty() &&
                             *field(previous, "preamble_epoch") == input.epoch &&
                             field(previous, "stable")->is_array();
        if (retain_stable) {
            wire_json::replace(&state, ir::Json::object());
            for (auto it = previous->begin(); it != previous->end(); ++it) {
                if (it.key() == "stable")
                    wire_json::put(&state, it.key(), ir::Json::array());
                else
                    wire_json::put(&state, it.key(), it.value());
            }
        } else
            wire_json::replace(&state, *previous);
        if (!visibility::truthy(&state))
            wire_json::replace(&state, {{"version", 1},
                                        {"stable", input.stable},
                                        {"sources", ir::Json::object()},
                                        {"events", ir::Json::object()}});
        if (!state.is_object() || *field(&state, "version") != 1)
            return Failure{"unsupported prompt context state version"};
        if (!valid_sources(field(&state, "sources")) || !field(&state, "events")->is_object() ||
            !field(&state, "stable")->is_array() ||
            (state.contains("preamble_sources") &&
             !valid_sources(field(&state, "preamble_sources"))))
            return Failure{"invalid prompt context source ledger"};
        auto previous_epoch = text(&state, "preamble_epoch");
        bool new_epoch = !input.epoch.empty() && previous_epoch != input.epoch;
        bool rebuild =
            (state.contains("boundary") && *field(&state, "boundary") != input.boundary) ||
            (new_epoch && !previous_epoch.empty());
        wire_json::put(&state, "boundary", input.boundary);
        auto remove_sources = [](ir::Json* sources, auto remove) {
            std::vector<std::string> obsolete;
            for (auto it = sources->cbegin(); it != sources->cend(); ++it)
                if (remove(it.key(), &*it))
                    obsolete.push_back(it.key());
            for (auto key = obsolete.cbegin(); key != obsolete.cend(); ++key)
                sources->erase(*key);
        };
        if (rebuild)
            state.erase("date_pin");
        if (new_epoch) {
            // On the first upgrade the existing unmarked canonical preamble wins
            // for the same continuity boundary, unless the epoch already has a pin.
            if (pinned_stable)
                wire_json::put(&state, "stable", *pinned_stable);
            else if (!previous_epoch.empty() ||
                     !field(old_metadata, state_key)->contains("stable") ||
                     *field(field(old_metadata, state_key), "boundary") != input.boundary)
                wire_json::put(&state, "stable", input.stable);
            wire_json::put(&state, "preamble_epoch", input.epoch);
            wire_json::put(&state, "preamble_sources",
                           pinned_sources ? *pinned_sources : ir::Json::object());
            if (pinned_sources) {
                auto* sources = &state["sources"];
                remove_sources(sources, [](std::string_view, ir::Json const* source) {
                    return truth(source, "instruction");
                });
                for (auto it = pinned_sources->begin(); it != pinned_sources->end(); ++it)
                    wire_json::put(sources, it.key(), *it);
            }
        } else if (input.epoch.empty() && rebuild)
            wire_json::put(&state, "stable", input.stable);
        auto sources = std::exchange(state["sources"], {});
        if (!input.epoch.empty()) {
            remove_sources(&sources, [](std::string_view key, ir::Json const*) {
                return key.starts_with("instruction:") && key.find(":persona:") != key.npos;
            });
        }
        sources.erase(std::string(summary_key));
        std::set<std::string, std::less<>> keys;
        std::vector<Candidate> events;
        ordered.reserve(input.candidates.size() + sources.size());
        for (auto item : transfer::Drain{std::exchange(input.candidates, {})}) {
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
                events.push_back(transfer::move(item));
            else {
                if (!keys.insert(item.key).second)
                    return Failure{"duplicate prompt context state key"};
                ordered.push_back(transfer::move(item));
            }
        }
        for (auto item = events.cbegin(); item != events.cend(); ++item)
            if (sources.contains(item->key) || keys.contains(item->key))
                return Failure{"context source cannot change from state to event within a turn"};
        for (auto it = sources.begin(); it != sources.end(); ++it) {
            if (keys.contains(it.key()) || truth(&*it, "withdrawn"))
                continue;
            Candidate item;
            item.key.assign(it.key());
            item.role = *field(&*it, "role") == "user" ? ir::Role::user : ir::Role::developer;
            item.title.assign(text(&*it, "title"));
            item.instruction = truth(&*it, "instruction");
            item.withdrawn = true;
            item.coverage_kind.assign(text(&*it, "coverage_kind"));
            item.semantic.assign(withdrawal_semantic(item.role, item.instruction));
            ordered.push_back(transfer::move(item));
        }
        for (auto event : transfer::Drain{transfer::move(events)})
            ordered.push_back(transfer::move(event));
        plan.additions.reserve(ordered.size() + bool(input.checklist));
        TextSemanticDigest text_digest;
        for (auto item = ordered.begin(); item != ordered.end(); ++item) {
            auto computed = item->semantic_source == SemanticSource::canonical_text
                                ? text_digest.hash(&*item)
                                : digest(item->semantic);
            if (std::holds_alternative<Failure>(computed))
                return std::get<Failure>(transfer::move(computed));
            auto hash = std::get<std::string>(transfer::move(computed));
            std::uint64_t revision = 1;
            ir::Json previous;
            bool changed = true;
            std::string title;
            if (item->kind == Kind::event) {
                auto* event_state = &state["events"];
                if (event_state->contains(item->event_key)) {
                    if ((*event_state)[item->event_key] != hash)
                        return Failure{"context event identity reused with different content"};
                    continue;
                }
                wire_json::put(event_state, item->event_key, hash);
                title.assign(item->title);
            } else {
                wire_json::replace(&previous, *field(&sources, item->key));
                auto prior = !previous.is_null();
                changed = !prior || *field(&previous, "digest") != hash;
                auto old_revision = number(&previous, "revision").value_or(0);
                if (item->source_revision) {
                    revision = *item->source_revision;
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
                title.assign(
                    strip(truth(&previous, "title") ? text(&previous, "title") : item->title));
                if (!truth(&previous, "title")) {
                    auto base = title.empty() ? std::string("Context") : title;
                    title.assign(base);
                    std::set<std::string, std::less<>> used;
                    for (auto source = sources.cbegin(); source != sources.cend(); ++source)
                        if (field(&*source, "title")->is_string())
                            used.insert(text(&*source, "title"));
                    for (std::size_t suffix = 2; used.contains(title); ++suffix)
                        title.assign(base + " (" + std::to_string(suffix) + ")");
                    if (prior) {
                        wire_json::put(&previous, "title", title);
                        wire_json::put(&sources[item->key], "title", title);
                    }
                }
                auto const* baseline = field(field(&state, "preamble_sources"), item->key);
                bool can_use_prefix =
                    input.epoch.empty() || !pinned_sources || *field(baseline, "digest") == hash;
                if (item->instruction && can_use_prefix &&
                    (rebuild || (!prior && !truth(&state, "initialized")))) {
                    wire_json::put(&sources, item->key,
                                   {{"digest", hash},
                                    {"revision", revision},
                                    {"role", role_name(item->role)},
                                    {"instruction", true},
                                    {"prefix", true},
                                    {"withdrawn", item->withdrawn},
                                    {"title", title}});
                    continue;
                }
                if (!changed && (truth(&previous, "prefix") ||
                                 visible->contains(text(&previous, "message_id"))))
                    continue;
                if (item->coverage_kind == "checklist") {
                    auto covered = coverage(&active, &*item);
                    if (!covered.empty()) {
                        wire_json::put(&sources, item->key,
                                       {{"digest", hash},
                                        {"revision", revision},
                                        {"message_id", covered},
                                        {"role", role_name(item->role)},
                                        {"withdrawn", item->withdrawn},
                                        {"coverage_kind", "checklist"},
                                        {"title", title}});
                        continue;
                    }
                }
            }
            auto identity = next_id(&state, turn_id);
            if (std::holds_alternative<Failure>(identity))
                return std::get<Failure>(transfer::move(identity));
            auto id = std::get<std::string>(transfer::move(identity));
            auto rendered = render(&*item, title, !previous.is_null(), id);
            if (std::holds_alternative<Failure>(rendered))
                return std::get<Failure>(transfer::move(rendered));
            auto message = std::get<ir::Message>(transfer::move(rendered));
            std::string_view action = item->withdrawn                   ? "withdraw"
                                      : item->kind == Kind::event       ? "occurred"
                                      : !previous.is_null() && !changed ? "restore"
                                                                        : "replace";
            message.owner.context.fields.assign(
                {{ir::ContextField::authored, true},
                 {ir::ContextField::scope_turn, std::string(turn_id)},
                 {ir::ContextField::key, item->key},
                 {ir::ContextField::kind,
                  std::string(item->kind == Kind::event ? "event" : "state")},
                 {ir::ContextField::source_revision, revision},
                 {ir::ContextField::withdrawn, item->withdrawn},
                 {ir::ContextField::title, title},
                 {ir::ContextField::action, std::string(action)}});
            if (item->kind == Kind::event)
                message.owner.context.fields.push_back(
                    {ir::ContextField::event_id, item->event_id});
            if (!previous.is_null())
                message.owner.context.fields.push_back(
                    {ir::ContextField::replaces_revision,
                     ir::import_context_value(ir::ContextField::replaces_revision,
                                              previous.value("revision", ir::Json(nullptr)))});
            plan.additions.push_back(transfer::move(message));
            if (item->kind == Kind::state)
                wire_json::put(&sources, item->key,
                               {{"digest", hash},
                                {"revision", revision},
                                {"message_id", id},
                                {"role", role_name(item->role)},
                                {"withdrawn", item->withdrawn},
                                {"instruction", item->instruction},
                                {"coverage_kind", item->coverage_kind},
                                {"title", title}});
        }
        std::set<std::string, std::less<>> excluded;
        if (state.contains("excluded")) {
            auto const* values = field(&state, "excluded");
            if (!values->is_array())
                return Failure{"invalid excluded context identities"};
            for (auto value = (*values).cbegin(); value != (*values).cend(); ++value) {
                if (!value->is_string())
                    return Failure{"invalid excluded context identity"};
                excluded.insert(value->get<std::string>());
            }
        }
        if (rebuild) {
            std::set<std::string, std::less<>> retained;
            for (auto source = sources.cbegin(); source != sources.cend(); ++source)
                if (!truth(&*source, "withdrawn") && !truth(&*source, "instruction") &&
                    field(&*source, "message_id")->is_string())
                    retained.insert(text(&*source, "message_id"));
            for (auto message = plan.additions.cbegin(); message != plan.additions.cend();
                 ++message)
                if (message->owner.context.text(ir::ContextField::kind) == "event")
                    retained.insert(message->message_id);
            auto exclude = [retained = &retained,
                            excluded = &excluded](ir::Message const* message) {
                if (excludable(message) && !retained->contains(message->message_id))
                    excluded->insert(message->message_id);
            };
            for (auto message : *active)
                exclude(message);
            for (auto message = plan.additions.cbegin(); message != plan.additions.cend();
                 ++message)
                exclude(&*message);
            wire_json::put(&state, "excluded", excluded);
        }
        if (input.checklist) {
            auto observed = observe_settled(&view);
            if (observed)
                return *observed;
            for (auto position : visible->checklist) {
                auto const* message = (*active)[position];
                if (!excluded.contains(message->message_id))
                    view.observe(message, turn_id);
            }
            auto fact = [state = &state, plan = &plan,
                         turn_id](std::string value,
                                  std::vector<ir::ContextEntry> details) -> std::optional<Failure> {
                auto identity = next_id(state, turn_id);
                if (std::holds_alternative<Failure>(identity))
                    return std::get<Failure>(transfer::move(identity));
                ir::Message message;
                message.role = ir::Role::user;
                message.parts.emplace_back(ir::Text{"Pal runtime: " + transfer::move(value)});
                message.message_id.assign(std::get<std::string>(transfer::move(identity)));
                message.semantic_kind.assign(std::string(context_kind));
                message.prompt_region = ir::Region::active_history;
                message.owner.context.fields.assign(
                    {{ir::ContextField::authored, true},
                     {ir::ContextField::history_fact, std::string("checklist")},
                     {ir::ContextField::scope_turn, std::string(turn_id)},
                     {ir::ContextField::kind, std::string("fact")}});
                for (auto entry : transfer::Drain{transfer::move(details)})
                    message.owner.context.fields.push_back(transfer::move(entry));
                plan->additions.push_back(transfer::move(message));
                return {};
            };
            auto const* checklist = &*input.checklist;
            if (!checklist->active && view.active == true) {
                if (auto error = fact("Checklist closed.",
                                      {{ir::ContextField::checklist_active, false},
                                       {ir::ContextField::remaining, std::vector<std::string>{}}}))
                    return *error;
            } else if (checklist->active) {
                auto count = checklist->remaining.size();
                auto reminder = "Checklist: " + std::to_string(count) + " unfinished steps.";
                if (view.remaining != checklist->remaining) {
                    reminder += '\n';
                    for (std::size_t i = 0; i < count; ++i) {
                        if (i)
                            reminder += '\n';
                        reminder += "- " + checklist->remaining[i];
                    }
                    if (auto error = fact(transfer::move(reminder),
                                          {{ir::ContextField::checklist_active, true},
                                           {ir::ContextField::remaining, checklist->remaining},
                                           {ir::ContextField::remaining_count,
                                            static_cast<std::uint64_t>(count)}}))
                        return *error;
                } else if (!view.reminder_seen && !truth(&state, "initialized")) {
                    if (auto error = fact(transfer::move(reminder),
                                          {{ir::ContextField::checklist_active, true},
                                           {ir::ContextField::remaining_count,
                                            static_cast<std::uint64_t>(count)}}))
                        return *error;
                }
            }
        }
        if (new_epoch && !pinned_sources) {
            ir::Json baseline = ir::Json::object();
            for (auto it = sources.begin(); it != sources.end(); ++it)
                if (truth(&*it, "instruction") && truth(&*it, "prefix") &&
                    !truth(&*it, "withdrawn"))
                    wire_json::put(&baseline, it.key(), *it);
            wire_json::put(&state, "preamble_sources", transfer::move(baseline));
        }
        wire_json::put(&state, "sources", transfer::move(sources));
        wire_json::put(&state, "initialized", true);
        if (retain_stable) {
            if (plan.additions.empty() && state.size() == previous->size()) {
                bool same = true;
                for (auto it = state.begin(); it != state.end() && same; ++it) {
                    auto old = previous->find(it.key());
                    same =
                        old != previous->end() &&
                        (it.key() == "stable" || submission_detail::json_equal(&it.value(), &*old));
                }
                if (same)
                    return Unchanged{};
            }
            wire_json::put(&state, "stable", previous->at("stable"));
        }
        wire_json::replace(&plan.state, std::exchange(state, {}));
        return std::exchange(plan, {});
    }
};
}
