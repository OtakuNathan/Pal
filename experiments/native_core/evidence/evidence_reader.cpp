// Validating streaming reader for the comparable-evidence v1 artifact.
//
// It yields (incarnation, lane declaration order, ordinal) without loading a
// long run, and rejects any artifact that cannot prove identity, completeness,
// lane continuity or causal links. A failure is a diagnostic exception, never a
// shorter comparable stream, so missing evidence cannot masquerade as equality.

#include "evidence_format.hpp"
#include "pal_native/python_edge.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace pal::native_v1 {
namespace {

using evidence_v1::kCountPrefix;
using evidence_v1::kCutCountPrefix;
using evidence_v1::kCutName;
using evidence_v1::kCompleteKey;
using evidence_v1::kFormat;
using evidence_v1::kFormatKey;
using evidence_v1::kHeaderName;
using evidence_v1::kIncarnationsKey;
using evidence_v1::kLanes;
using evidence_v1::kLockName;
using evidence_v1::kRecordPrefix;

using LaneKey = std::pair<std::uint64_t, std::int64_t>;

[[noreturn]] void fail(std::string const& message) { throw std::runtime_error("evidence: " + message); }

void require(bool condition, std::string const& message) {
    if (!condition) {
        fail(message);
    }
}

std::string read_text(std::filesystem::path const& path, std::string const& what) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        fail(what + ": cannot open " + path.filename().string());
    }
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (!stream.eof() && stream.fail()) {
        fail(what + ": cannot read " + path.filename().string());
    }
    return text;
}

std::map<std::string, std::string> read_pairs(std::filesystem::path const& path,
                                              std::string const& what) {
    auto const text = read_text(path, what);
    std::map<std::string, std::string> pairs;
    std::size_t start = 0;
    while (start < text.size()) {
        auto const end = text.find('\n', start);
        auto const length = end == std::string::npos ? std::string::npos : end - start;
        auto const line = std::string_view(text).substr(start, length);
        if (!line.empty()) {
            auto const separator = line.find('=');
            require(separator != std::string_view::npos && separator > 0, what + ": malformed line");
            std::string const key(line.substr(0, separator));
            require(pairs.emplace(key, std::string(line.substr(separator + 1))).second,
                    what + ": duplicate key " + key);
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return pairs;
}

std::string const& lookup(std::map<std::string, std::string> const& pairs, std::string const& key,
                          std::string const& what) {
    auto const found = pairs.find(key);
    require(found != pairs.end(), what + " has no " + key);
    return found->second;
}

std::uint64_t parse_unsigned(std::string_view text, std::string const& what) {
    require(!text.empty(), what + " is empty");
    std::uint64_t value = 0;
    for (char const character : text) {
        require(character >= '0' && character <= '9', what + " is not an unsigned integer");
        auto const digit = static_cast<std::uint64_t>(character - '0');
        require(value <= (UINT64_MAX - digit) / 10U, what + " overflows");
        value = value * 10U + digit;
    }
    return value;
}

constexpr std::array<EvidenceLane, 7> kLaneValues{
    EvidenceLane::resident, EvidenceLane::history, EvidenceLane::provider, EvidenceLane::tool,
    EvidenceLane::outbox,   EvidenceLane::delivery, EvidenceLane::closure};

// Comparable payload schema. The reader is the only component that validates the
// stored bytes: the writer constructs them, but a CRC-correct record can still
// hold a payload that is not a v1 observation. Records are parsed and checked
// against the declared lane array, so a schema mismatch is a diagnostic instead
// of comparable evidence.

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject>
        content;
};

void append_utf8(std::string& out, std::uint32_t code_point) {
    if (code_point <= 0x7FU) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
        out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else if (code_point <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
    }
}

bool is_digit(char character) noexcept { return character >= '0' && character <= '9'; }

// Strict RFC 8259 parser: one value, no trailing content, bounded depth.
class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    std::optional<JsonValue> document() {
        JsonValue value;
        if (!parse_value(value, 0)) {
            return std::nullopt;
        }
        skip_space();
        if (position_ != text_.size()) {
            return std::nullopt;
        }
        return value;
    }

private:
    static constexpr std::size_t kMaxDepth = 64;

    void skip_space() noexcept {
        while (position_ < text_.size()) {
            auto const character = text_[position_];
            if (character != ' ' && character != '\t' && character != '\n' && character != '\r') {
                break;
            }
            ++position_;
        }
    }

    bool consume(std::string_view spelled) noexcept {
        if (text_.substr(position_, spelled.size()) != spelled) {
            return false;
        }
        position_ += spelled.size();
        return true;
    }

    bool parse_value(JsonValue& out, std::size_t depth) {
        skip_space();
        if (position_ >= text_.size() || depth > kMaxDepth) {
            return false;
        }
        switch (text_[position_]) {
        case '{': return parse_object(out, depth);
        case '[': return parse_array(out, depth);
        case '"': {
            std::string text;
            if (!parse_string(text)) {
                return false;
            }
            out.content = std::move(text);
            return true;
        }
        case 't':
            if (!consume("true")) return false;
            out.content = true;
            return true;
        case 'f':
            if (!consume("false")) return false;
            out.content = false;
            return true;
        case 'n':
            if (!consume("null")) return false;
            out.content = std::nullptr_t{};
            return true;
        default: return parse_number(out);
        }
    }

    bool parse_object(JsonValue& out, std::size_t depth) {
        ++position_; // '{'
        JsonObject object;
        skip_space();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            out.content = std::move(object);
            return true;
        }
        while (true) {
            skip_space();
            std::string key;
            if (position_ >= text_.size() || text_[position_] != '"' || !parse_string(key)) {
                return false;
            }
            skip_space();
            if (position_ >= text_.size() || text_[position_] != ':') {
                return false;
            }
            ++position_;
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == '}') {
                ++position_;
                out.content = std::move(object);
                return true;
            }
            return false;
        }
    }

    bool parse_array(JsonValue& out, std::size_t depth) {
        ++position_; // '['
        JsonArray items;
        skip_space();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            out.content = std::move(items);
            return true;
        }
        while (true) {
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            items.push_back(std::move(value));
            skip_space();
            if (position_ >= text_.size()) {
                return false;
            }
            if (text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (text_[position_] == ']') {
                ++position_;
                out.content = std::move(items);
                return true;
            }
            return false;
        }
    }

    bool parse_string(std::string& out) {
        ++position_; // opening quote
        while (position_ < text_.size()) {
            auto const character = static_cast<unsigned char>(text_[position_]);
            if (character == '"') {
                ++position_;
                return true;
            }
            if (character < 0x20U) {
                return false;
            }
            if (character != '\\') {
                out.push_back(static_cast<char>(character));
                ++position_;
                continue;
            }
            ++position_;
            if (position_ >= text_.size()) {
                return false;
            }
            switch (text_[position_]) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                auto const high = parse_hex4();
                if (!high.has_value()) {
                    return false;
                }
                std::uint32_t code_point = *high;
                if (code_point >= 0xD800U && code_point <= 0xDBFFU) {
                    if (!consume("\\u")) {
                        return false;
                    }
                    auto const low = parse_hex4();
                    if (!low.has_value() || *low < 0xDC00U || *low > 0xDFFFU) {
                        return false;
                    }
                    code_point = 0x10000U + ((code_point - 0xD800U) << 10U) + (*low - 0xDC00U);
                } else if (code_point >= 0xDC00U && code_point <= 0xDFFFU) {
                    return false;
                }
                append_utf8(out, code_point);
                continue;
            }
            default: return false;
            }
            ++position_;
        }
        return false;
    }

    std::optional<std::uint32_t> parse_hex4() noexcept {
        ++position_; // 'u'
        if (position_ + 4U > text_.size()) {
            return std::nullopt;
        }
        std::uint32_t value = 0;
        for (int digit_index = 0; digit_index < 4; ++digit_index) {
            auto const character = text_[position_++];
            std::uint32_t digit = 0;
            if (character >= '0' && character <= '9') {
                digit = static_cast<std::uint32_t>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                digit = static_cast<std::uint32_t>(character - 'a') + 10U;
            } else if (character >= 'A' && character <= 'F') {
                digit = static_cast<std::uint32_t>(character - 'A') + 10U;
            } else {
                return std::nullopt;
            }
            value = value * 16U + digit;
        }
        return value;
    }

    bool parse_number(JsonValue& out) {
        auto const start = position_;
        if (position_ < text_.size() && text_[position_] == '-') {
            ++position_;
        }
        if (position_ >= text_.size()) {
            return false;
        }
        if (text_[position_] == '0') {
            ++position_;
        } else if (text_[position_] >= '1' && text_[position_] <= '9') {
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        } else {
            return false;
        }
        bool integral = true;
        if (position_ < text_.size() && text_[position_] == '.') {
            integral = false;
            ++position_;
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            integral = false;
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) {
                ++position_;
            }
            if (position_ >= text_.size() || !is_digit(text_[position_])) {
                return false;
            }
            while (position_ < text_.size() && is_digit(text_[position_])) {
                ++position_;
            }
        }
        auto const token = text_.substr(start, position_ - start);
        if (integral) {
            std::int64_t number = 0;
            auto const parsed = std::from_chars(token.data(), token.data() + token.size(), number);
            if (parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size()) {
                out.content = number;
                return true;
            }
        }
        std::string const text(token);
        char* end = nullptr;
        double const number = std::strtod(text.c_str(), &end);
        if (end != text.c_str() + text.size() || !std::isfinite(number)) {
            return false;
        }
        out.content = number;
        return true;
    }

    std::string_view text_;
    std::size_t position_ = 0;
};

using JsonNames = std::initializer_list<std::string_view>;

bool json_null(JsonValue const& value) { return std::holds_alternative<std::nullptr_t>(value.content); }
bool json_bool(JsonValue const& value) { return std::holds_alternative<bool>(value.content); }
bool json_text(JsonValue const& value) { return std::holds_alternative<std::string>(value.content); }
JsonArray const* json_array(JsonValue const& value) { return std::get_if<JsonArray>(&value.content); }
std::string const* json_string(JsonValue const& value) {
    return std::get_if<std::string>(&value.content);
}

bool json_count(JsonValue const& value) {
    auto const number = std::get_if<std::int64_t>(&value.content);
    return number != nullptr && *number >= 0;
}

bool json_named(JsonValue const& value, JsonNames const& names) {
    auto const text = json_string(value);
    if (text == nullptr) {
        return false;
    }
    for (auto const name : names) {
        if (*text == name) {
            return true;
        }
    }
    return false;
}

bool fault_named(JsonValue const& value) {
    return json_named(value, {"schema", "stale", "unavailable", "revoked", "cancelled",
                              "outbox_rejected", "closure_pending", "transport", "unsupported"});
}

bool extent_named(JsonValue const& value) {
    return json_named(value, {"not_applied", "applied", "uncertain"});
}

bool memory_named(JsonValue const& value) {
    return json_named(value, {"closed", "pending", "unconfirmed"});
}

bool close_point_named(JsonValue const& value) {
    return json_named(value, {"not_attempted", "saved", "degraded", "unconfirmed"});
}

// RFC 4648 standard padded base64, so a consumer can decode the compared bytes.
bool is_base64(std::string_view text) {
    if (text.empty()) {
        return true;
    }
    if (text.size() % 4U != 0U) {
        return false;
    }
    std::size_t data = text.size();
    while (data > 0 && text[data - 1] == '=') {
        --data;
    }
    if (text.size() - data > 2U) {
        return false;
    }
    for (std::size_t index = 0; index < data; ++index) {
        auto const character = text[index];
        auto const alphabet = (character >= 'A' && character <= 'Z') ||
                              (character >= 'a' && character <= 'z') ||
                              (character >= '0' && character <= '9') || character == '+' ||
                              character == '/';
        if (!alphabet) {
            return false;
        }
    }
    return true;
}

// resident.hpp TraceOp declaration spellings; an effect_kind and an identity op
// name the same operation, so both columns validate against this one set.
bool operation_named(JsonValue const& value) {
    return json_named(value, {"open", "preflight", "interject", "generate", "accept", "invoke",
                              "seal_round", "reply", "close_turn", "present_update"});
}

// identity(x): null, [turn,kind,generation] or [turn,kind,generation,op,sequence].
bool identity_ok(JsonValue const& value) {
    if (json_null(value)) {
        return true;
    }
    auto const items = json_array(value);
    if (items == nullptr || (items->size() != 3 && items->size() != 5)) {
        return false;
    }
    if (!json_text((*items)[0]) || !json_named((*items)[1], {"chat", "background"}) ||
        !json_count((*items)[2])) {
        return false;
    }
    if (items->size() == 5) {
        if (!operation_named((*items)[3]) || !json_count((*items)[4])) {
            return false;
        }
    }
    return true;
}

// reduction(r): [attempted, identity(subject), identity(expected), phase].
bool reduction_ok(JsonValue const& value) {
    auto const items = json_array(value);
    if (items == nullptr || items->size() != 4) {
        return false;
    }
    return json_named((*items)[0], {"admit", "program_finished", "cancel", "task_finished",
                                    "effect_completion"}) &&
           identity_ok((*items)[1]) && identity_ok((*items)[2]) &&
           json_named((*items)[3], {"idle", "running", "finalizing"});
}

// decision_or_status is the declared value for the alternative its mark selects.
bool resident_decision_ok(std::string_view mark, JsonValue const& decision) {
    if (mark == "queued_user" || mark == "local_reply_accepted") {
        return json_text(decision);
    }
    if (mark == "reserved" || mark == "released") {
        return json_named(decision, {"chat", "background"});
    }
    if (mark == "admission_refused") {
        auto const items = json_array(decision);
        return items != nullptr && items->size() == 2 &&
               json_named((*items)[0], {"chat", "background"}) &&
               json_named((*items)[1], {"eligible", "barrier", "running", "finalizing",
                                        "draining", "user_priority"});
    }
    if (mark == "safe_point") {
        return json_count(decision);
    }
    if (mark == "effect_submitted") {
        return json_named(decision, {"queued"});
    }
    if (mark == "effect_rejected") {
        return json_named(decision, {"queued", "full", "closed", "invalid"});
    }
    if (mark == "effect_completed") {
        if (json_named(decision, {"ok"})) {
            return true;
        }
        auto const items = json_array(decision);
        if (items == nullptr || items->size() < 2) {
            return false;
        }
        if (json_named((*items)[0], {"fault"})) {
            return items->size() == 3 && fault_named((*items)[1]) && extent_named((*items)[2]);
        }
        if (json_named((*items)[0], {"close"})) {
            return items->size() == 4 && memory_named((*items)[1]) &&
                   close_point_named((*items)[2]) &&
                   (json_null((*items)[3]) || fault_named((*items)[3]));
        }
        return false;
    }
    if (mark == "batch_accepted") {
        return json_null(decision);
    }
    if (mark == "result_recorded") {
        auto const items = json_array(decision);
        return items != nullptr && items->size() == 2 && json_text((*items)[0]) &&
               json_bool((*items)[1]);
    }
    if (mark == "stop_latched") {
        return json_named(decision, {"stop_after_batch"});
    }
    if (mark == "point_saved") {
        return json_named(decision, {"saved"});
    }
    if (mark == "point_degraded") {
        return json_named(decision, {"degraded"});
    }
    if (mark == "program_finished") {
        return json_named(decision, {"completed", "interrupted", "aborted"});
    }
    if (mark == "cleanup_pending") {
        auto const items = json_array(decision);
        return items != nullptr && items->size() == 3 && memory_named((*items)[0]) &&
               close_point_named((*items)[1]) &&
               (json_null((*items)[2]) || fault_named((*items)[2]));
    }
    if (mark == "stale" || mark == "illegal") {
        return reduction_ok(decision);
    }
    if (mark == "failure") {
        auto const items = json_array(decision);
        return items != nullptr && items->size() == 2 && fault_named((*items)[0]) &&
               extent_named((*items)[1]);
    }
    return false;
}

// Nullopt when the payload is the declared v1 array for its lane. A resident
// payload also reports its mark, so the reader can validate the observations the
// selected path requires without re-parsing comparable evidence.
std::optional<std::string> payload_defect(EvidenceLane lane, std::string_view payload,
                                          std::string* resident_mark = nullptr) {
    if (!evidence_v1::is_utf8(payload)) {
        return "payload is not UTF-8";
    }
    auto const parsed = JsonParser(payload).document();
    if (!parsed.has_value()) {
        return "payload is not one JSON value";
    }
    auto const items = json_array(*parsed);
    if (items == nullptr) {
        return "payload is not a JSON array";
    }
    if (items->size() < 3) {
        return "payload has no [turn,generation,round] prefix";
    }
    if (!json_null((*items)[0]) && !json_text((*items)[0])) {
        return "turn is not a string or null";
    }
    if (!json_null((*items)[1]) && !json_count((*items)[1])) {
        return "generation is not a count or null";
    }
    if (!json_null((*items)[2]) && !json_count((*items)[2])) {
        return "round is not a count or null";
    }
    switch (lane) {
    case EvidenceLane::resident: {
        if (items->size() != 7) {
            return "resident is not [turn,generation,round,mark,effect_kind,effect_sequence,"
                   "decision_or_status]";
        }
        auto const mark = json_string((*items)[3]);
        if (mark == nullptr) {
            return "resident mark is not a string";
        }
        if (resident_mark != nullptr) {
            *resident_mark = *mark;
        }
        if (!json_null((*items)[4]) && !operation_named((*items)[4])) {
            return "resident effect_kind is not a v1 TraceOp or null";
        }
        if (!json_null((*items)[5]) && !json_count((*items)[5])) {
            return "resident effect_sequence is not a count or null";
        }
        if (!resident_decision_ok(*mark, (*items)[6])) {
            return "resident decision_or_status does not match mark " + *mark;
        }
        return std::nullopt;
    }
    case EvidenceLane::history: {
        if (items->size() != 5) {
            return "history is not [turn,generation,round,boundary,ordered_L1_turns]";
        }
        if (!json_named((*items)[3], {"admission", "round", "close", "restore"})) {
            return "history boundary is not a v1 boundary";
        }
        return std::nullopt;
    }
    case EvidenceLane::provider: {
        if (items->size() != 8) {
            return "provider is not [turn,generation,round,body,prefix,ordered_tools,replay,"
                   "route]";
        }
        auto const body = json_array((*items)[3]);
        if (body == nullptr || body->size() != 2) {
            return "provider body is not [tag,value]";
        }
        if (json_named((*body)[0], {"bytes"})) {
            auto const encoded = json_string((*body)[1]);
            if (encoded == nullptr) {
                return "provider bytes body is not a base64 string";
            }
            if (!is_base64(*encoded)) {
                return "provider bytes body is not RFC 4648 standard padded base64";
            }
            return std::nullopt;
        }
        if (!json_named((*body)[0], {"json"})) {
            return "provider body tag is not bytes or json";
        }
        return std::nullopt;
    }
    case EvidenceLane::tool: {
        if (items->size() != 7) {
            return "tool is not [turn,generation,round,stage,call_id,name,value]";
        }
        if (!json_named((*items)[3], {"issue", "result", "fault"})) {
            return "tool stage is not issue, result or fault";
        }
        if (!json_text((*items)[4]) || !json_text((*items)[5])) {
            return "tool call_id or name is not a string";
        }
        return std::nullopt;
    }
    case EvidenceLane::outbox: {
        if (items->size() != 7) {
            return "outbox is not [turn,generation,round,stage,reply_id,binding,text]";
        }
        if (!json_named((*items)[3], {"accepted", "rejected", "uncertain"})) {
            return "outbox stage is not accepted, rejected or uncertain";
        }
        if (!json_null((*items)[4]) && !json_text((*items)[4])) {
            return "outbox reply_id is not a string or null";
        }
        if (!json_text((*items)[6])) {
            return "outbox text is not a string";
        }
        return std::nullopt;
    }
    case EvidenceLane::delivery: {
        if (items->size() != 6) {
            return "delivery is not [turn,generation,round,stage,reply_id,status]";
        }
        if (!json_named((*items)[3], {"delivered", "failed", "uncertain"})) {
            return "delivery stage is not delivered, failed or uncertain";
        }
        if (!json_text((*items)[4])) {
            return "delivery reply_id is not a string";
        }
        return std::nullopt;
    }
    case EvidenceLane::closure: {
        if (items->size() != 9) {
            return "closure is not [turn,generation,round,exit_kind,memory_state,close_point,"
                   "fault_kind,extent,admission_fenced]";
        }
        if (!json_named((*items)[3], {"completed", "interrupted", "aborted"})) {
            return "closure exit_kind is not a v1 ExitKind";
        }
        if (!memory_named((*items)[4])) {
            return "closure memory_state is not a v1 MemoryStatus";
        }
        if (!close_point_named((*items)[5])) {
            return "closure close_point is not a v1 ClosePoint";
        }
        if (!json_null((*items)[6]) && !fault_named((*items)[6])) {
            return "closure fault_kind is not a v1 FaultKind or null";
        }
        if (!extent_named((*items)[7])) {
            return "closure extent is not a v1 Extent";
        }
        if (!json_bool((*items)[8])) {
            return "closure admission_fenced is not a boolean";
        }
        return std::nullopt;
    }
    }
    return "payload names an unknown lane";
}

std::int64_t lane_index(EvidenceLane lane) noexcept {
    for (std::size_t index = 0; index < kLaneValues.size(); ++index) {
        if (kLaneValues[index] == lane) {
            return static_cast<std::int64_t>(index);
        }
    }
    return -1;
}

class StreamingReader final : public EvidenceReader {
public:
    StreamingReader(std::filesystem::path directory, EvidenceHeader header,
                    std::uint64_t incarnations, std::map<LaneKey, std::uint64_t> declared)
        : directory_(std::move(directory)), header_(header), incarnations_(incarnations),
          declared_(std::move(declared)) {}

    EvidenceHeader header() const override { return header_; }

    std::optional<EvidenceRecord> next() override;

private:
    std::uint64_t declared_count(std::uint64_t incarnation, std::int64_t lane) const {
        auto const found = declared_.find({incarnation, lane});
        require(found != declared_.end(), "completed run declares no count for this lane");
        return found->second;
    }

    void open_lane();
    EvidenceRecord parse(std::string const& line);
    std::vector<EvidenceId> parse_causes(std::string_view text, EvidenceId const& current);
    void record_resident_mark(std::string_view mark);
    void validate_required_observations() const;

    std::filesystem::path directory_;
    EvidenceHeader header_;
    std::uint64_t incarnations_;
    std::map<LaneKey, std::uint64_t> declared_;
    std::map<LaneKey, std::uint64_t> seen_;
    std::uint64_t incarnation_ = 1;
    std::size_t lane_ = 0;
    std::uint64_t ordinal_ = 0; // records already yielded in the current lane
    bool queued_user_seen_ = false;
    bool reserved_seen_ = false;
    std::ifstream stream_;
    bool done_ = false;
};

// The selected path's resident account: every completed replay queues input and
// admits a turn, and both origins observe those marks the same way. A lane that a
// fixture never exercises (an unaccepted stream has no outbox, a revoked tool has
// a fault instead of a result) is not a path-wide requirement, so a stage that
// was never recorded is still a diagnostic only when its own record is malformed.
void StreamingReader::record_resident_mark(std::string_view mark) {
    queued_user_seen_ = queued_user_seen_ || mark == "queued_user";
    reserved_seen_ = reserved_seen_ || mark == "reserved";
}

void StreamingReader::validate_required_observations() const {
    require(queued_user_seen_,
            "the completed run is missing the resident queued_user observation its selected "
            "path requires");
    require(reserved_seen_,
            "the completed run is missing the resident reserved observation its selected path "
            "requires");
}

std::optional<EvidenceRecord> StreamingReader::next() {
    while (true) {
        if (done_) {
            return std::nullopt;
        }
        if (lane_ >= kLanes.size()) {
            ++incarnation_;
            lane_ = 0;
            if (incarnation_ > incarnations_) {
                validate_required_observations();
                done_ = true;
                return std::nullopt;
            }
        }
        if (!stream_.is_open()) {
            open_lane();
        }
        std::string line;
        if (!std::getline(stream_, line)) {
            require(stream_.eof(), "lane file cannot be read");
            auto const declared = declared_count(incarnation_, static_cast<std::int64_t>(lane_));
            require(ordinal_ == declared,
                    "lanes hold " + std::to_string(ordinal_) + " records but the completed run "
                    "declares " + std::to_string(declared));
            stream_.close();
            stream_.clear();
            ordinal_ = 0;
            ++lane_;
            continue;
        }
        require(!stream_.eof(), "lane file ends with a truncated record");
        require(line.empty() || line.back() != '\r', "record line is not canonical");
        return parse(line);
    }
}

void StreamingReader::open_lane() {
    auto const path = directory_ / evidence_v1::incarnation_directory(incarnation_) /
                      evidence_v1::lane_file(kLanes[lane_]);
    require(std::filesystem::is_regular_file(path), "completed run is missing a lane file");
    stream_.open(path, std::ios::binary);
    require(stream_.is_open(), "lane file cannot be opened");
    ordinal_ = 0;
}

EvidenceRecord StreamingReader::parse(std::string const& line) {
    auto const checksum_separator = line.rfind(' ');
    require(checksum_separator != std::string::npos, "record line has no checksum");
    std::string_view const body(line.data(), checksum_separator);
    std::string_view const checksum(line.data() + checksum_separator + 1,
                                    line.size() - checksum_separator - 1);
    require(checksum.size() == 8, "record checksum is not eight hexadecimal digits");
    require(evidence_v1::crc32_hex(body) == checksum,
            "record checksum mismatch: corrupted or truncated write");

    std::array<std::string_view, 5> head{};
    std::size_t cursor = 0;
    for (auto& field : head) {
        auto const space = body.find(' ', cursor);
        require(space != std::string_view::npos, "record header is incomplete");
        field = body.substr(cursor, space - cursor);
        cursor = space + 1;
    }
    require(head[0] == kRecordPrefix, "line is not a v1 record");
    require(head[1] == kLanes[lane_], "record names another lane than its lane file");
    require(parse_unsigned(head[2], "record incarnation") == incarnation_,
            "record names another incarnation than its directory");
    auto const ordinal = parse_unsigned(head[3], "record ordinal");
    require(ordinal == ordinal_ + 1, "record ordinals are not contiguous from one");

    auto const space = body.find(' ', cursor);
    require(space != std::string_view::npos, "record has no payload");
    auto const declared_length = parse_unsigned(body.substr(cursor, space - cursor),
                                                "record payload length");
    auto const payload = body.substr(space + 1);
    require(payload.size() == declared_length, "record payload length mismatch");
    std::string mark;
    if (auto const defect = payload_defect(kLaneValues[lane_], payload, &mark); defect.has_value()) {
        fail("record payload is not a v1 " + std::string(kLanes[lane_]) + " observation: " +
             *defect);
    }
    if (lane_ == static_cast<std::size_t>(lane_index(EvidenceLane::resident))) {
        record_resident_mark(mark);
    }

    EvidenceRecord record;
    record.id = EvidenceId{incarnation_, kLaneValues[lane_], ordinal};
    record.causes = parse_causes(head[4], record.id);
    record.payload = std::string(payload);

    ++ordinal_;
    seen_[{incarnation_, static_cast<std::int64_t>(lane_)}] = ordinal_;
    return record;
}

std::vector<EvidenceId> StreamingReader::parse_causes(std::string_view text, EvidenceId const& current) {
    std::vector<EvidenceId> causes;
    if (text == "-") {
        return causes;
    }
    std::size_t start = 0;
    while (start <= text.size()) {
        auto const comma = text.find(',', start);
        auto const item = text.substr(start, comma == std::string_view::npos ? comma : comma - start);
        auto const first = item.find(':');
        require(first != std::string_view::npos, "cause is not incarnation:lane:ordinal");
        auto const second = item.find(':', first + 1);
        require(second != std::string_view::npos, "cause is not incarnation:lane:ordinal");

        EvidenceId cause;
        cause.incarnation = parse_unsigned(item.substr(0, first), "cause incarnation");
        auto const lane = evidence_v1::lane_ordinal(item.substr(first + 1, second - first - 1));
        require(lane >= 0, "cause names an unknown lane");
        cause.lane = kLaneValues[static_cast<std::size_t>(lane)];
        cause.ordinal = parse_unsigned(item.substr(second + 1), "cause ordinal");

        require(cause.incarnation <= incarnation_, "cause names a later incarnation");
        auto const position = std::make_pair(cause.incarnation, lane);
        auto const here = std::make_pair(incarnation_, static_cast<std::int64_t>(lane_));
        require(position < here || (position == here && cause.ordinal < current.ordinal),
                "cause does not precede this observation");
        auto const seen = seen_.find(position);
        require(seen != seen_.end() && seen->second >= cause.ordinal,
                "cause has no earlier observation");
        if (!causes.empty()) {
            auto const previous_lane = lane_index(causes.back().lane);
            require(causes.back().incarnation < cause.incarnation ||
                        (causes.back().incarnation == cause.incarnation &&
                         (previous_lane < lane ||
                          (previous_lane == lane && causes.back().ordinal < cause.ordinal))),
                    "causes are not sorted unique in stream order");
        }
        causes.push_back(cause);

        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return causes;
}

} // namespace

std::unique_ptr<EvidenceReader> read_evidence(std::filesystem::path const& evidence_dir,
                                              FixtureCorpus const& corpus,
                                              EvidenceOrigin expected) {
    require(std::filesystem::is_directory(evidence_dir),
            "there is no evidence run at " + evidence_dir.string());
    require(!std::filesystem::exists(evidence_dir / kLockName),
            "a writer still owns this evidence run");
    auto const header_path = evidence_dir / kHeaderName;
    require(std::filesystem::is_regular_file(header_path),
            "the run has no v1 header, so it is incomplete");
    auto const pairs = read_pairs(header_path, "evidence header");
    require(lookup(pairs, std::string(kFormatKey), "evidence header") == kFormat,
            "the evidence header declares an unknown format version");

    auto const origin_name = lookup(pairs, "origin", "evidence header");
    std::optional<EvidenceOrigin> origin;
    if (origin_name == "native") {
        origin = EvidenceOrigin::native;
    } else if (origin_name == "reference") {
        origin = EvidenceOrigin::reference;
    }
    require(origin.has_value(), "the evidence header declares an unknown origin");
    require(*origin == expected, "the evidence origin does not match the expected reader");

    auto const script = evidence_v1::parse_script(lookup(pairs, "script", "evidence header"));
    require(script.has_value(), "the evidence header declares an unknown script");
    require(*script == corpus.selection.script,
            "the evidence selection does not match the corpus");
    auto const wire = evidence_v1::parse_wire(lookup(pairs, "wire", "evidence header"));
    require(wire.has_value(), "the evidence header declares an unknown wire");
    require(*wire == corpus.selection.wire, "the evidence wire does not match the corpus");

    auto const digest = lookup(pairs, "corpus_sha256", "evidence header");
    require(digest.size() == 64 && digest.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos,
            "the evidence header has no corpus digest");
    require(digest == corpus.sha256, "the evidence corpus digest does not match the corpus");

    require(lookup(pairs, std::string(kCompleteKey), "evidence header") == "true",
            "the run was not finalized, so it is not complete evidence");
    auto const incarnations =
        parse_unsigned(lookup(pairs, std::string(kIncarnationsKey), "evidence header"),
                       "incarnation count");
    require(incarnations >= 1, "the run declares no incarnation");

    std::map<LaneKey, std::uint64_t> declared;
    for (std::uint64_t incarnation = 1; incarnation <= incarnations; ++incarnation) {
        for (std::size_t lane = 0; lane < kLanes.size(); ++lane) {
            auto const key = std::string(kCountPrefix) + "." + std::to_string(incarnation) + "." +
                             std::string(kLanes[lane]);
            declared[{incarnation, static_cast<std::int64_t>(lane)}] =
                parse_unsigned(lookup(pairs, key, "evidence header"), "lane record count");
        }
    }
    // Required observation for every selected terminal path: the resident lane is
    // the session's own admission-to-release account, so a completed run without it
    // evidences nothing. Other lanes depend on the fixture (a revoked tool has a
    // fault record, an unaccepted stream has no outbox), so their presence is
    // enforced per observation by continuity, links and schema instead.
    auto const resident_lane = lane_index(EvidenceLane::resident);
    bool resident_observed = false;
    for (std::uint64_t incarnation = 1; incarnation <= incarnations; ++incarnation) {
        resident_observed = resident_observed || declared[{incarnation, resident_lane}] > 0;
    }
    require(resident_observed,
            "the completed run holds no resident observation, so the selected path is not "
            "evidenced");

    for (std::uint64_t incarnation = 1; incarnation <= incarnations; ++incarnation) {
        auto const run_directory = evidence_dir / evidence_v1::incarnation_directory(incarnation);
        require(std::filesystem::is_directory(run_directory),
                "the completed run is missing incarnation " + std::to_string(incarnation));
        for (std::size_t lane = 0; lane < kLanes.size(); ++lane) {
            auto const lane_path = run_directory / evidence_v1::lane_file(kLanes[lane]);
            require(std::filesystem::is_regular_file(lane_path),
                    "the completed run is missing a lane file");
        }
        if (incarnation == incarnations) {
            continue; // the final incarnation is finalized, not sealed
        }
        auto const cut_path = run_directory / kCutName;
        require(std::filesystem::is_regular_file(cut_path),
                "incarnation " + std::to_string(incarnation) +
                    " has no sealed restart cut, so its prefix is unverified");
        auto const cut = read_pairs(cut_path, "restart cut");
        require(lookup(cut, std::string(kFormatKey), "restart cut") == kFormat,
                "the restart cut declares an unknown format version");
        for (std::size_t lane = 0; lane < kLanes.size(); ++lane) {
            auto const key = std::string(kCutCountPrefix) + "." + std::string(kLanes[lane]);
            auto const sealed = parse_unsigned(lookup(cut, key, "restart cut"), "sealed prefix");
            require(sealed <= declared[{incarnation, static_cast<std::int64_t>(lane)}],
                    "a restart cut claims more records than the completed run holds");
        }
    }

    // A record outside the declared incarnations would be silently ignored.
    std::error_code error;
    for (auto const& entry : std::filesystem::directory_iterator(evidence_dir, error)) {
        if (error) {
            fail("the evidence directory cannot be listed");
        }
        if (!entry.is_directory()) {
            continue;
        }
        auto const name = entry.path().filename().string();
        if (name.rfind("inc-", 0) != 0) {
            continue;
        }
        auto const suffix = std::string_view(name).substr(4);
        require(!suffix.empty() && suffix.find_first_not_of("0123456789") == std::string_view::npos,
                "the evidence directory holds an unexpected entry " + name);
        auto const value = parse_unsigned(suffix, "incarnation directory");
        if (value <= incarnations) {
            continue;
        }
        require(std::filesystem::is_empty(entry.path()),
                "incarnation " + std::to_string(value) + " holds records that are not declared");
    }

    EvidenceHeader header{expected, corpus.selection, digest};
    return std::make_unique<StreamingReader>(evidence_dir, header, incarnations, std::move(declared));
}

} // namespace pal::native_v1
