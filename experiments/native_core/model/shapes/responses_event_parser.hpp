#pragma once
#include "pal_native/json_tokens.hpp"
#include "wire_dfa.hpp"
#include "official_wire_vocabulary.inc"
#include <array>
#include <cmath>
#include <limits>
#include <type_traits>

// The lexer owns JSON syntax (including escapes, UTF-8 and number grammar).
// Its scalar SAX tokens go directly into the compiled event schema. No event
// DOM is constructed; only the explicitly retained replay subtrees use JSON.
// All borrows below are synchronous to the parser invocation.
namespace pal::native_v1::model::shapes::responses_wire {
using wire_dfa::Literal;
using wire_dfa::Name;
using wire_dfa::NameDfa;

enum class Field : std::uint8_t {
    type,
    sequence,
    output,
    item_id,
    content,
    summary,
    delta,
    text,
    refusal,
    arguments,
    response,
    item,
    part,
    annotation,
    annotation_index,
    logprobs,
    reasoning,
    transformations,
    diagnostics,
    usage,
    output_items,
    provider_id,
    model,
    provider,
    service_tier,
    unknown
};
using Mask = std::uint32_t;
constexpr Mask bit(Field value) noexcept {
    return Mask{1} << static_cast<unsigned>(value);
}
template <Field... Fields> inline constexpr Mask fields = (Mask{0} | ... | bit(Fields));
using FieldDfa = NameDfa<
    Field, Name<"type", Field::type>, Name<"sequence_number", Field::sequence>,
    Name<"output_index", Field::output>, Name<"item_id", Field::item_id>,
    Name<"content_index", Field::content>, Name<"summary_index", Field::summary>,
    Name<"delta", Field::delta>, Name<"text", Field::text>, Name<"refusal", Field::refusal>,
    Name<"arguments", Field::arguments>, Name<"response", Field::response>,
    Name<"item", Field::item>, Name<"part", Field::part>, Name<"annotation", Field::annotation>,
    Name<"annotation_index", Field::annotation_index>, Name<"logprobs", Field::logprobs>,
    Name<"reasoning", Field::reasoning>, Name<"input_transformations", Field::transformations>,
    Name<"prompt_cache_diagnostics", Field::diagnostics>, Name<"usage", Field::usage>,
    Name<"output", Field::output_items>, Name<"id", Field::provider_id>,
    Name<"model", Field::model>, Name<"provider", Field::provider>,
    Name<"service_tier", Field::service_tier>>;
constexpr std::string_view evidence_key(Field field) noexcept {
    switch (field) {
    case Field::reasoning:
        return "reasoning";
    case Field::transformations:
        return "input_transformations";
    case Field::diagnostics:
        return "prompt_cache_diagnostics";
    case Field::usage:
        return "usage";
    case Field::output_items:
        return "output";
    case Field::provider_id:
        return "id";
    case Field::model:
        return "model";
    case Field::provider:
        return "provider";
    case Field::service_tier:
        return "service_tier";
    default:
        return {};
    }
}

enum class Kind {
    created,
    progress,
    completed,
    incomplete,
    error,
    failed,
    item_added,
    item_done,
    content_added,
    summary_added,
    text_delta,
    summary_delta,
    text_done,
    summary_done,
    content_done,
    summary_done_part,
    arguments_delta,
    arguments_done,
    refusal_delta,
    refusal_done,
    queued,
    reasoning_text_delta,
    reasoning_text_done,
    annotation_added,
    keepalive,
    bare
};
// One declaration generates the name matcher and the corresponding required
// value fields. Optional envelope extras are accepted as before; an event's
// required values must be present, non-null and of the declared type.
template <Literal NameValue, Kind Event, Field... Required> struct EventSpec {
    using NameEntry = Name<NameValue, Event>;
    static constexpr auto kind = Event;
    static constexpr auto name = NameValue.view();
    static constexpr Mask required = fields<Required...>;
};
struct Contract {
    Kind kind;
    std::string_view name;
    Mask required;
};
template <class... Specs> struct Schema {
    using Dfa = NameDfa<Kind, typename Specs::NameEntry...>;
    static constexpr auto contracts =
        std::array{Contract{Specs::kind, Specs::name, Specs::required}...};
    static_assert([]() consteval {
        for (std::size_t i = 0; i < contracts.size(); ++i)
            if (static_cast<std::size_t>(contracts[i].kind) != i)
                return false;
        return true;
    }());
    static constexpr std::optional<Contract> find(std::string_view name) noexcept {
        auto tag = Dfa::match(name);
        if (!tag)
            return {};
        return contracts[static_cast<std::size_t>(*tag)];
    }
};
using Events =
    Schema<EventSpec<"response.created", Kind::created, Field::response>,
           EventSpec<"response.in_progress", Kind::progress, Field::response>,
           EventSpec<"response.completed", Kind::completed, Field::response>,
           EventSpec<"response.incomplete", Kind::incomplete, Field::response>,
           EventSpec<"error", Kind::error>, EventSpec<"response.failed", Kind::failed>,
           EventSpec<"response.output_item.added", Kind::item_added, Field::output, Field::item>,
           EventSpec<"response.output_item.done", Kind::item_done, Field::output, Field::item>,
           EventSpec<"response.content_part.added", Kind::content_added, Field::output,
                     Field::content, Field::part>,
           EventSpec<"response.reasoning_summary_part.added", Kind::summary_added, Field::output,
                     Field::summary, Field::part>,
           EventSpec<"response.output_text.delta", Kind::text_delta, Field::output, Field::content,
                     Field::delta>,
           EventSpec<"response.reasoning_summary_text.delta", Kind::summary_delta, Field::output,
                     Field::summary, Field::delta>,
           EventSpec<"response.output_text.done", Kind::text_done, Field::output, Field::content,
                     Field::text>,
           EventSpec<"response.reasoning_summary_text.done", Kind::summary_done, Field::output,
                     Field::summary, Field::text>,
           EventSpec<"response.content_part.done", Kind::content_done, Field::output,
                     Field::content, Field::part>,
           EventSpec<"response.reasoning_summary_part.done", Kind::summary_done_part, Field::output,
                     Field::summary, Field::part>,
           EventSpec<"response.function_call_arguments.delta", Kind::arguments_delta, Field::output,
                     Field::delta>,
           EventSpec<"response.function_call_arguments.done", Kind::arguments_done, Field::output,
                     Field::arguments>,
           EventSpec<"response.refusal.delta", Kind::refusal_delta, Field::output, Field::content,
                     Field::delta>,
           EventSpec<"response.refusal.done", Kind::refusal_done, Field::output, Field::content,
                     Field::refusal>,
           EventSpec<"response.queued", Kind::queued, Field::response>,
           EventSpec<"response.reasoning_text.delta", Kind::reasoning_text_delta, Field::output,
                     Field::content, Field::delta>,
           EventSpec<"response.reasoning_text.done", Kind::reasoning_text_done, Field::output,
                     Field::content, Field::text>,
           EventSpec<"response.output_text.annotation.added", Kind::annotation_added, Field::output,
                     Field::content, Field::annotation_index, Field::annotation>,
           // Transport-only control frame documented by the Responses background
           // streaming guide (separate connection counter, not a semantic cursor).
           EventSpec<"keepalive", Kind::keepalive, Field::sequence>>;
static_assert(FieldDfa::match("output_index") == Field::output);
static_assert(!FieldDfa::match("output_ind"));
static_assert(Events::find("response.output_text.delta")->kind == Kind::text_delta);

// Value record: the grammar has already admitted the event and its required
// fields. Scalars never pass through ir::Json. Only the retained replay
// response/item/part are open values interpreted by the existing semantic
// validator, which also preserves their original wire representation.
struct Event {
    Kind kind = Kind::bare;
    std::string_view name; // refers to compiled schema constants, not input
    std::optional<std::int64_t> sequence;
    std::optional<std::string> item_id;
    std::int64_t output = 0, content = 0, summary = 0, annotation_index = 0;
    std::string delta, text, refusal, arguments;
    ir::Json logprobs; // output-text only; retained for terminal evidence
    ir::Json payload;  // response, item or part, depending on event contract
    ir::Json evidence; // only selected outer reporting subtrees; null for ordinary deltas
};
inline ir::Error syntax(std::string_view why) {
    return {ir::ErrorKind::syntax, why};
}
inline ir::Error schema(std::string_view why) {
    return {ir::ErrorKind::schema, why};
}
inline ir::Error limit(std::string_view why) {
    return {ir::ErrorKind::limit, why};
}

// One scalar-lexer sink. The nested stack is confined to an individual
// parse; it is a JSON construction stack, not a second stream state machine.
// All nested values satisfy the same duplicate/range/depth/node rules as IR.
class Sink final : public ir::JsonTokenSink {
    using Json = ir::Json;
    struct Nested {
        std::optional<Json> value; // retained replay subtree only
        bool object;
        std::optional<std::string> key;
        std::vector<std::string> ignored_keys;
    };
    std::vector<Nested> nested_;
    std::vector<std::string> unknown_;
    Field field_ = Field::unknown;
    Mask seen_ = 0, good_ = 0, nonnull_ = 0;
    std::size_t nodes_ = 0;
    bool root_ = false, closed_ = false;
    std::string type_;
    Event event_;
    // At most three replay subtrees in an unvalidated event. The contract
    // selects exactly one at finish; unrelated fields are not semantic facts.
    Json response_, item_, part_, annotation_;
    ir::Status failure_;
    bool refuse(ir::Error error) {
        failure_ = error;
        return false;
    }
    bool node() {
        return ++nodes_ <= 2'000'000 || refuse(limit("IR JSON node limit"));
    }
    bool nested_value(Json value) {
        if (nested_.empty()) {
            mark(false, true);
            if (auto key = evidence_key(field_); !key.empty()) {
                if (value.is_object() || value.is_array())
                    event_.evidence[std::string(key)] = std::move(value);
                return true;
            }
            if (field_ == Field::logprobs && value.is_array()) {
                event_.logprobs = std::move(value);
                good_ |= bit(field_);
                return true;
            }
            if (value.is_object()) {
                switch (field_) {
                case Field::response:
                    response_ = std::move(value);
                    break;
                case Field::item:
                    item_ = std::move(value);
                    break;
                case Field::part:
                    part_ = std::move(value);
                    break;
                case Field::annotation:
                    annotation_ = std::move(value);
                    break;
                default:
                    return true;
                }
                good_ |= bit(field_);
            }
            return true;
        }
        auto& top = nested_.back();
        if (!top.value)
            return true;
        if (!top.object)
            top.value->push_back(std::move(value));
        else {
            if (!top.key || top.value->contains(*top.key))
                return refuse(schema("duplicate or missing JSON key"));
            (*top.value)[std::move(*top.key)] = std::move(value);
            top.key.reset();
        }
        return true;
    }
    bool scalar_root() {
        if (!root_ || closed_)
            return refuse(schema("invalid responses event"));
        return node();
    }
    void mark(bool good, bool nonnull) noexcept {
        if (field_ != Field::unknown) {
            if (good)
                good_ |= bit(field_);
            if (nonnull)
                nonnull_ |= bit(field_);
        }
    }
    template <class Number> bool integer(Number value) {
        if (!scalar_root())
            return false;
        if (!nested_.empty())
            return !nested_.back().value || nested_value(Json(value));
        bool valid = true;
        if constexpr (std::is_signed_v<Number>)
            valid = value >= 0;
        else
            valid = value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
        if (valid) {
            auto number = static_cast<std::int64_t>(value);
            switch (field_) {
            case Field::sequence:
                event_.sequence = number;
                break;
            case Field::output:
                event_.output = number;
                break;
            case Field::content:
                event_.content = number;
                break;
            case Field::summary:
                event_.summary = number;
                break;
            case Field::annotation_index:
                event_.annotation_index = number;
                break;
            default:
                valid = false;
                break;
            }
        }
        mark(valid, true);
        return true;
    }
    template <class Value> bool generic_scalar(Value value) {
        if (!scalar_root())
            return false;
        if (!nested_.empty())
            return !nested_.back().value || nested_value(Json(value));
        mark(false, !std::is_same_v<Value, std::nullptr_t>);
        return true;
    }
    bool begin(bool object) {
        if (!root_) {
            if (!object)
                return refuse(schema("invalid responses event"));
            root_ = true;
            return node();
        }
        if (nested_.size() + 1 >= 128)
            return refuse(limit("IR JSON depth limit"));
        if (!node())
            return false;
        const bool retained =
            nested_.empty() ? ((field_ == Field::response || field_ == Field::item ||
                                field_ == Field::part || field_ == Field::annotation) &&
                               object) ||
                                  (field_ == Field::logprobs && !object) ||
                                  (!evidence_key(field_).empty() &&
                                   (field_ == Field::reasoning || field_ == Field::diagnostics ||
                                    field_ == Field::usage || field_ == Field::transformations ||
                                    field_ == Field::output_items))
                            : nested_.back().value.has_value();
        std::optional<Json> value;
        if (retained)
            value.emplace(object ? Json::object() : Json::array());
        nested_.push_back({std::move(value), object, {}, {}});
        return true;
    }
    bool end() {
        if (nested_.empty()) {
            closed_ = true;
            return true;
        }
        auto value = std::move(nested_.back().value);
        nested_.pop_back();
        if (value)
            return nested_value(std::move(*value));
        if (nested_.empty())
            mark(false, true);
        return true;
    }

  public:
    bool null() override {
        // The official annotation-added event uniquely permits a present null
        // annotation. It is an advisory placeholder, never a fabricated citation.
        if (nested_.empty() && field_ == Field::annotation) {
            if (!scalar_root())
                return false;
            mark(true, false);
            return true;
        }
        return generic_scalar(nullptr);
    }
    bool boolean(bool value) override {
        return generic_scalar(value);
    }
    bool number_integer(number_integer_t value) override {
        return integer(value);
    }
    bool number_unsigned(number_unsigned_t value) override {
        return integer(value);
    }
    bool number_float(number_float_t value, string_t const& token) override {
        if (!std::isfinite(value) || token.find_first_of(".eE") == token.npos)
            return refuse(schema("JSON number outside native range"));
        return generic_scalar(value);
    }
    bool string(string_t& value) override {
        if (!scalar_root())
            return false;
        if (!nested_.empty())
            return !nested_.back().value || nested_value(Json(std::move(value)));
        if (field_ == Field::provider_id || field_ == Field::model || field_ == Field::provider ||
            field_ == Field::service_tier) {
            event_.evidence[std::string(evidence_key(field_))] = std::move(value);
            mark(true, true);
            return true;
        }
        bool valid = true;
        switch (field_) {
        case Field::type:
            type_ = std::move(value);
            break;
        case Field::item_id:
            event_.item_id = std::move(value);
            break;
        case Field::delta:
            event_.delta = std::move(value);
            break;
        case Field::text:
            event_.text = std::move(value);
            break;
        case Field::refusal:
            event_.refusal = std::move(value);
            break;
        case Field::arguments:
            event_.arguments = std::move(value);
            break;
        default:
            valid = false;
            break;
        }
        mark(valid, true);
        return true;
    }
    bool start_object(std::size_t) override {
        return begin(true);
    }
    bool start_array(std::size_t) override {
        return begin(false);
    }
    bool key(string_t& value) override {
        if (!nested_.empty()) {
            auto& parent = nested_.back();
            if (parent.value)
                parent.key = std::move(value);
            else {
                for (auto const& key : parent.ignored_keys)
                    if (key == value)
                        return refuse(schema("duplicate or missing JSON key"));
                parent.ignored_keys.push_back(std::move(value));
            }
            return true;
        }
        field_ = FieldDfa::match(value).value_or(Field::unknown);
        if (field_ == Field::unknown) {
            for (auto const& known : unknown_)
                if (known == value)
                    return refuse(schema("duplicate or missing JSON key"));
            unknown_.push_back(std::move(value));
        } else {
            if (seen_ & bit(field_))
                return refuse(schema("duplicate or missing JSON key"));
            seen_ |= bit(field_);
        }
        return true;
    }
    bool end_object() override {
        return end();
    }
    bool end_array() override {
        return end();
    }
    ir::Status error() const noexcept override {
        return failure_;
    }
    ir::Result<Event> finish() && {
        if (!root_ || !closed_ || !nested_.empty())
            return failure_.value_or(syntax("invalid canonical IR JSON"));
        if (nonnull_ & bit(Field::sequence) & ~good_)
            return schema("invalid responses sequence");
        if (!(nonnull_ & bit(Field::type)))
            return std::move(event_); // explicit bare-terminal compatibility
        if (!(good_ & bit(Field::type)))
            return schema("invalid responses event type");
        auto contract = Events::find(type_);
        if (!contract)
            return schema(official_wire::ResponsesEvent::match(type_)
                              ? "documented responses event is outside the admitted profile"
                              : "unknown responses event");
        if ((good_ & contract->required) != contract->required)
            return schema("missing or invalid responses event field");
        if (contract->kind == Kind::keepalive &&
            (seen_ != fields<Field::type, Field::sequence> || !unknown_.empty()))
            return schema("unexpected responses keepalive field");
        if ((contract->required & bit(Field::output)) && contract->kind != Kind::item_added &&
            (nonnull_ & bit(Field::item_id) & ~good_))
            return schema("invalid responses event item identity");
        if (contract->kind == Kind::text_delta || contract->kind == Kind::text_done) {
            if ((seen_ & bit(Field::logprobs)) && !(good_ & bit(Field::logprobs)))
                return schema("invalid responses logprobs");
        } else if (nonnull_ & bit(Field::logprobs))
            return schema("responses logprobs outside output text");
        event_.kind = contract->kind;
        event_.name = contract->name;
        if (contract->required & bit(Field::response))
            event_.payload = std::move(response_);
        else if (contract->required & bit(Field::item))
            event_.payload = std::move(item_);
        else if (contract->required & bit(Field::part))
            event_.payload = std::move(part_);
        else if (contract->required & bit(Field::annotation))
            event_.payload = std::move(annotation_);
        return std::move(event_);
    }
};
inline ir::Result<Event> parse(std::string_view input,
                               ir::JsonScanMode mode = ir::JsonScanMode::automatic) {
    Sink sink;
    if (auto error = ir::scan_json(input, sink, mode))
        return *error;
    return std::move(sink).finish();
}
}
