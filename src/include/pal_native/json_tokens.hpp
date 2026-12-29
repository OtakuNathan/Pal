#pragma once
#include "pal_native/transfer.hpp"
#include <concepts>
#include <set>
#include "pal_native/prompt_ir.hpp"

namespace pal::native_v1::ir {
// Synchronous token consumer, independent of the scanner implementation.
// A string token transfers its owning value; sinks may move it into their
// typed record. No scanner storage, views or callbacks escape scan_json.

template <class T>
concept JsonTokenSink = requires(T* sink, const T* view, std::string_view text, std::size_t size) {
    { sink->null() } -> std::same_as<bool>;
    { sink->boolean(true) } -> std::same_as<bool>;
    { sink->number_integer(std::int64_t{}) } -> std::same_as<bool>;
    { sink->number_unsigned(std::uint64_t{}) } -> std::same_as<bool>;
    { sink->number_float(double{}, text) } -> std::same_as<bool>;
    { sink->string(std::string{}) } -> std::same_as<bool>;
    { sink->key(std::string{}) } -> std::same_as<bool>;
    { sink->start_array(size) } -> std::same_as<bool>;
    { sink->start_object(size) } -> std::same_as<bool>;
    { sink->end_array() } -> std::same_as<bool>;
    { sink->end_object() } -> std::same_as<bool>;
    { view->error() } noexcept -> std::same_as<Status>;
};
// The original reference lexer is retained for explicit differential checks.
// The new scalar and vector classifiers share one bounded JSON grammar.
enum class JsonScanMode { reference, scalar, scalar_batch, avx2, avx512, automatic, neon };
[[nodiscard]] bool json_scan_available(JsonScanMode mode) noexcept;
// Explicit scanner selection for canonical DOM differential verification.
[[nodiscard]] Result<Json> parse_json(std::string_view input, JsonScanMode mode);
// Cold configuration only: decoded member names and exact owning JSON
// value lexemes. Reuses the bounded scanner grammar without converting
// numbers, so opaque discovery data never enters the wire numeric domain.
struct JsonObjectMember {
    std::string key, value;
};
using JsonObjectMembers = std::vector<JsonObjectMember>;
[[nodiscard]] Result<JsonObjectMembers> split_json_object(std::string_view input);
// Same raw numeric domain, with duplicate keys refused at every depth.
// Durable owner records use this without weakening the typed IR decoder.
[[nodiscard]] Result<JsonObjectMembers> split_json_object_strict(std::string_view input);
namespace json_detail {
constexpr bool whitespace(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
struct Masks {
    std::uint64_t special = 0, nonspace = 0;
};

using Classifier = Masks (*)(std::string_view) noexcept;
Result<Classifier> select_classifier(std::string_view input, JsonScanMode mode);
using Numeric = std::variant<std::int64_t, std::uint64_t, double>;
struct Lexer {
    std::string_view input_;
    Classifier classify;
    std::size_t base = std::numeric_limits<std::size_t>::max();
    Masks masks{};
    std::size_t locate(std::size_t at, bool in_string) noexcept;
    Lexer(std::string_view input, Classifier fn) : input_(input), classify(fn) {}
    std::size_t pos_ = 0, nodes_ = 0;
    Status failure_;
    bool fail(ErrorKind kind, std::string_view why) noexcept {
        failure_.emplace(kind, why);
        return false;
    }
    bool invalid() noexcept {
        return fail(ErrorKind::syntax, "invalid canonical IR JSON");
    }
    bool node() noexcept {
        return ++nodes_ <= 2'000'000 || fail(ErrorKind::limit, "IR JSON node limit");
    }
    bool has() const noexcept {
        return pos_ < input_.size();
    }
    char peek() const noexcept {
        return has() ? input_[pos_] : '\0';
    }
    void space() noexcept {
        if (has() && whitespace(static_cast<unsigned char>(peek())))
            pos_ = locate(pos_, false);
    }
    bool consume(char value) noexcept {
        if (has() && input_[pos_] == value) {
            ++pos_;
            return true;
        }
        return false;
    }
    bool literal(std::string_view text) noexcept {
        if (!input_.substr(pos_).starts_with(text))
            return invalid();
        pos_ += text.size();
        return true;
    }

    bool hex4(std::uint32_t* value) noexcept;
    bool escape(std::string* out);
    bool utf8() noexcept;
    bool read_string(std::string* out);
    bool number(Numeric* output);
};
template <class Sink, bool StrictKeys = false> class Scanner {
    static constexpr bool Raw = std::same_as<Sink, JsonObjectMembers>;
    Lexer lex;
    Sink sink_;
    bool number() {
        if constexpr (Raw)
            return lex.number(nullptr);
        else {
            auto start = lex.pos_;
            Numeric token;
            if (!lex.number(&token))
                return false;
            if (auto n = std::get_if<std::int64_t>(&token))
                return sink_->number_integer(*n);
            if (auto n = std::get_if<std::uint64_t>(&token))
                return sink_->number_unsigned(*n);
            return sink_->number_float(std::get<double>(token),
                                       lex.input_.substr(start, lex.pos_ - start));
        }
    }
    bool end_object() {
        if constexpr (Raw)
            return true;
        else
            return sink_->end_object();
    }
    bool end_array() {
        if constexpr (Raw)
            return true;
        else
            return sink_->end_array();
    }
    bool object(unsigned depth) {
        if (depth >= 128)
            return lex.fail(ErrorKind::limit, "IR JSON depth limit");
        ++lex.pos_;
        if constexpr (!Raw)
            if (!sink_->start_object(std::numeric_limits<std::size_t>::max()))
                return false;
        lex.space();
        if (lex.consume('}'))
            return end_object();
        std::conditional_t<StrictKeys, std::set<std::string, std::less<>>, std::monostate> keys;
        do {
            lex.space();
            std::string key;
            if (!lex.read_string(&key))
                return false;
            if constexpr (StrictKeys)
                if (!keys.insert(key).second)
                    return lex.fail(ErrorKind::schema, "duplicate JSON object member");
            if constexpr (!Raw)
                if (!sink_->key(transfer::move(key)))
                    return false;
            lex.space();
            if (!lex.consume(':'))
                return lex.invalid();
            if constexpr (Raw) {
                lex.space();
                auto start = lex.pos_;
                if (!value(depth + 1))
                    return false;
                if (depth == 0)
                    sink_.push_back({transfer::move(key),
                                     std::string(lex.input_.substr(start, lex.pos_ - start))});
            } else if (!value(depth + 1))
                return false;
            lex.space();
            if (lex.consume('}'))
                return end_object();
        } while (lex.consume(','));
        return lex.invalid();
    }
    bool array(unsigned depth) {
        if (depth >= 128)
            return lex.fail(ErrorKind::limit, "IR JSON depth limit");
        ++lex.pos_;
        if constexpr (!Raw)
            if (!sink_->start_array(std::numeric_limits<std::size_t>::max()))
                return false;
        lex.space();
        if (lex.consume(']'))
            return end_array();
        do {
            if (!value(depth + 1))
                return false;
            lex.space();
            if (lex.consume(']'))
                return end_array();
        } while (lex.consume(','));
        return lex.invalid();
    }
    bool value(unsigned depth) {
        lex.space();
        if (!lex.has() || !lex.node())
            return lex.has() ? false : lex.invalid();
        switch (lex.peek()) {
        case '{':
            return object(depth);
        case '[':
            return array(depth);
        case '"': {
            std::string token;
            if constexpr (Raw)
                return lex.read_string(&token);
            else
                return lex.read_string(&token) && sink_->string(transfer::move(token));
        }
        case 't':
            if constexpr (Raw)
                return lex.literal("true");
            else
                return lex.literal("true") && sink_->boolean(true);
        case 'f':
            if constexpr (Raw)
                return lex.literal("false");
            else
                return lex.literal("false") && sink_->boolean(false);
        case 'n':
            if constexpr (Raw)
                return lex.literal("null");
            else
                return lex.literal("null") && sink_->null();
        default:
            return number();
        }
    }

  public:
    Scanner(std::string_view input, Classifier fn, Sink sink)
        : lex(input, fn), sink_(transfer::move(sink)) {}
    Status run()
        requires(!Raw)
    {
        if (lex.input_.starts_with("\xef\xbb\xbf"))
            lex.pos_ = 3;
        if (!value(0))
            return lex.failure_.value_or(
                sink_->error().value_or(Error{ErrorKind::syntax, "invalid canonical IR JSON"}));
        lex.space();
        if (lex.has())
            return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
        return sink_->error();
    }
    Result<JsonObjectMembers> members()
        requires Raw
    {
        if (lex.input_.starts_with("\xef\xbb\xbf"))
            lex.pos_ = 3;
        lex.space();
        if (lex.peek() != '{')
            return Error{ErrorKind::schema, "expected JSON object"};
        if (!value(0))
            return lex.failure_.value_or(Error{ErrorKind::syntax, "invalid JSON object"});
        lex.space();
        if (lex.has())
            return Error{ErrorKind::syntax, "invalid JSON object"};
        std::set<std::string, std::less<>> seen;
        for (auto member = sink_.cbegin(); member != sink_.cend(); ++member)
            if (!seen.insert(member->key).second)
                return Error{ErrorKind::schema, "duplicate JSON object member"};
        return std::exchange(sink_, {});
    }
};
template <JsonTokenSink T> struct ScalarLexer final {
    using string_t = Json::string_t;
    using number_float_t = Json::number_float_t;
    using number_integer_t = Json::number_integer_t;
    using number_unsigned_t = Json::number_unsigned_t;
    lease::access::exclusive_access<T> sink;
    explicit ScalarLexer(lease::access::exclusive_access<T> consumer)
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
}
template <JsonTokenSink T>
[[nodiscard]] Status scan_json(std::string_view input, lease::access::exclusive_access<T> sink) {
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    // The scalar text lexer treats raw NUL as end of input. Refuse a truncated
    // prefix before scanning, including for schema-specific consumers.
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    json_detail::ScalarLexer<T> lexer(transfer::move(sink));
    if (!Json::sax_parse(input.begin(), input.end(), &lexer))
        return lexer.error().value_or(Error{ErrorKind::syntax, "invalid canonical IR JSON"});
    return lexer.error();
}

template <JsonTokenSink T>
[[nodiscard]] Status scan_json(std::string_view input, lease::access::exclusive_access<T> sink,
                               JsonScanMode mode) {
    if (mode == JsonScanMode::reference)
        return scan_json(input, transfer::move(sink));
    auto classifier = json_detail::select_classifier(input, mode);
    if (std::holds_alternative<Error>(classifier))
        return std::get<Error>(classifier);
    return json_detail::Scanner<decltype(sink)>(
               input, std::get<json_detail::Classifier>(classifier), transfer::move(sink))
        .run();
}
}
