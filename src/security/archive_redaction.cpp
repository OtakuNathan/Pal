#include "archive_redaction.hpp"
#include "archive_unicode.inc"
#include "../include/pal_native/interop/octets/character.hpp"
#include <array>
#include "../include/pal_native/transfer.hpp"
#include <memory>
#include <optional>
#include <string_view>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <nlohmann/json.hpp>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && defined(__cpp_exceptions)
#error "archive redaction must disable exceptions"
#endif

namespace pal::native_v1::security {
namespace {
using Failure = ArchiveRedactionFailure;
// The build-time oracle's exact classes, not PCRE2's changing Unicode
// database. Disable case-fold expansion inside the boundary predicate.
#define S PAL_ARCHIVE_SPACE
#define W "(?-i:[" PAL_ARCHIVE_WORD "])"
#define B "(?:(?<!" W ")(?=" W ")|(?<=" W ")(?!" W "))"
#define I "[i\\x{130}\\x{131}]"
#define CI "A-Za-z\\x{130}\\x{131}"
enum class Rule : std::size_t {
    escaped,
    bearer,
    assignment,
    uri,
    telegram_url,
    telegram_token,
    service_bearer,
    query,
    pem,
    token,
    header,
    count
};
struct Pattern {
    const char* text;
    uint32_t flags;
};
// Quoted-string bodies are possessive: neither alternative can consume an
// unescaped closing quote. This preserves greedy matches without building
// one backtracking frame per escaped character (large captured text is normal).
constexpr std::array patterns{
    Pattern{R"rx((?<!\\)"(?:[^"\\]|\\.)*+")rx", 0},
    Pattern{"(bearer[" S "]+)[^" S ",;]+", PCRE2_CASELESS},
    Pattern{"([\"']?(?:password|passwd|(?:access|refresh|auth)[_-]?token|token|ap" I
            "[_-]?key|secret)[\"']?[" S "]*[=:][" S "]*)"
            R"rx((?:"(?:\\.|[^"\\])*+"|'(?:\\.|[^'\\])*+'|\[redacted\]|)rx"
            "[^" S ",;}\\]]+)",
            PCRE2_CASELESS},
    Pattern{"(?<![a-zA-Z0-9+.-])([a-zA-Z][a-zA-Z0-9+.-]*://)[^/@" S "]+:[^/@" S "]+@", 0},
    Pattern{"(https?://ap" I "\\.telegram\\.org/(?:"
            "f" I "le/)?bot)[^/" S "\\\"']+",
            PCRE2_CASELESS},
    Pattern{B "bot[" PAL_ARCHIVE_DECIMAL "]{5,}:[" CI "0-9_-]{20,}" B, PCRE2_CASELESS},
    Pattern{"(" B "bearer[" S "]+)[" CI "0-9._~+\\-/=]{8,}", PCRE2_CASELESS},
    Pattern{"([?&](?:access_token|ap" I "_key|ap" I "key|key|secret|password|author" I "zat" I
            "on)=)[^&" S "\\\"']+",
            PCRE2_CASELESS},
    Pattern{"-----BEGIN [A-Z ]*PRIVATE KEY-----[\\s\\S]*?-----END [A-Z ]*PRIVATE KEY-----", 0},
    Pattern{B "(?:sk-[A-Za-z0-9_-]{20,}|gh[pousr]_[A-Za-z0-9_]{20,}|AKIA[A-Z0-9]{16})" B, 0},
    Pattern{"^([" S "]*(?:cook" I "e|set-cook" I "e|(?:proxy-)?author" I "zat" I "on)[" S "]*:[" S
            "]*)[^\\r\\n]+",
            PCRE2_CASELESS | PCRE2_MULTILINE}};
#undef S
#undef W
#undef B
#undef I
#undef CI
static_assert(patterns.size() == static_cast<std::size_t>(Rule::count));
struct CodeDrop {
    void operator()(pcre2_code* value) const noexcept {
        pcre2_code_free(value);
    }
};
using Code = std::unique_ptr<pcre2_code, CodeDrop>;
using Match = std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)>;
using Context = std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)>;

// PCRE2 writes the failure location synchronously. Its returned code owns
// separate storage and is released exclusively by CodeDrop.
struct CompiledPattern {
    int error{};
    PCRE2_SIZE at{};
    Code code;
    explicit CompiledPattern(Pattern pattern)
        : code(pcre2_compile(interop::octets(pattern.text), PCRE2_ZERO_TERMINATED,
                             PCRE2_UTF | PCRE2_UCP | pattern.flags, &error, &at, nullptr)) {}
};
template <std::size_t... I> auto compile_rules(std::index_sequence<I...>) {
    return std::array{CompiledPattern(patterns[I])...};
}
enum class Prefix { preserve, discard };
// All matches consume at least one byte. Use an independent output buffer;
// do not repeatedly revalidate UTF-8 or move the remainder of a long input.
struct Masker {
    std::string* text; // Synchronous, scoped to the owning call.
    std::optional<Failure> diagnostic(unsigned depth);
    std::optional<Failure> service();
    Match match{pcre2_match_data_create(2, nullptr), pcre2_match_data_free};
    Context context{pcre2_match_context_create(nullptr), pcre2_match_context_free};

    template <class Replace> std::optional<Failure> apply(Rule rule, Replace replace) {
        static const auto rules = compile_rules(std::make_index_sequence<patterns.size()>{});
        auto* code = rules[static_cast<std::size_t>(rule)].code.get();
        if (!code || !match || !context)
            return Failure::pattern_unavailable;
        // Explicit refusal rather than emitting a partially masked archive.
        pcre2_set_match_limit(context.get(), 10000000);
        pcre2_set_depth_limit(context.get(), 10000);
        std::string output;
        std::size_t at = 0;
        bool found = false;
        for (;;) {
            auto count = pcre2_match(code, interop::octets(text->data()), text->size(), at,
                                     found ? PCRE2_NO_UTF_CHECK : 0, match.get(), context.get());
            if (count == PCRE2_ERROR_NOMATCH)
                break;
            if (count <= 0) {
                if (count == PCRE2_ERROR_MATCHLIMIT || count == PCRE2_ERROR_DEPTHLIMIT ||
                    count == PCRE2_ERROR_HEAPLIMIT || count == PCRE2_ERROR_NOMEMORY)
                    return Failure::resource_limit;
                return Failure::invalid_text;
            }
            auto* pair = pcre2_get_ovector_pointer(match.get());
            const auto begin = pair[0], end = pair[1];
            if (begin < at || end <= begin || end > text->size())
                return Failure::invalid_text;
            if (!found)
                output.reserve(text->size());
            found = true;
            output.append(*text, at, begin - at);
            auto group = count > 1 ? std::string_view(*text).substr(pair[2], pair[3] - pair[2])
                                   : std::string_view{};
            auto replacement = replace(std::string_view(*text).substr(begin, end - begin), group);
            if (auto* failure = std::get_if<Failure>(&replacement))
                return *failure;
            output.append(std::get<std::string>(replacement));
            at = end;
        }
        if (found) {
            output.append(*text, at, text->size() - at);
            text->assign(transfer::move(output));
        }
        return {};
    }
    std::optional<Failure> replace(Rule rule, std::string_view marker, Prefix prefix) {
        return apply(rule, [=](std::string_view, std::string_view group) -> ArchiveRedaction {
            return std::string(prefix == Prefix::preserve ? group : std::string_view{})
                .append(marker);
        });
    }
};

bool contains_surrogate_escape(std::string_view encoded) noexcept {
    auto hex = [](char value) {
        return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
               (value >= 'A' && value <= 'F');
    };
    for (std::size_t at = 0; at + 1 < encoded.size(); ++at) {
        if (encoded[at] != '\\')
            continue;
        if (encoded[at + 1] == 'u' && at + 5 < encoded.size() &&
            (encoded[at + 2] == 'D' || encoded[at + 2] == 'd') &&
            ((encoded[at + 3] >= '8' && encoded[at + 3] <= '9') ||
             (encoded[at + 3] >= 'a' && encoded[at + 3] <= 'f') ||
             (encoded[at + 3] >= 'A' && encoded[at + 3] <= 'F')) &&
            hex(encoded[at + 4]) && hex(encoded[at + 5]))
            return true;
        ++at; // skip an escaped slash, not a second escape
    }
    return false;
}
std::optional<Failure> Masker::diagnostic(unsigned depth) {
    if (depth == 64)
        return Failure::resource_limit;
    if (text->find('\\') != std::string::npos) {
        auto error = apply(
            Rule::escaped, [depth](std::string_view encoded, std::string_view) -> ArchiveRedaction {
                if (encoded.find('\\') == std::string_view::npos)
                    return std::string(encoded);
                auto decoded = nlohmann::json::parse(encoded, nullptr, false);
                if (!decoded.is_string()) {
                    // Python accepts isolated UTF-16 surrogates, which cannot be safely
                    // serialized as UTF-8. Refuse those candidates rather than bypassing
                    // the nested masking rule. Other malformed quotes are literal text.
                    if (contains_surrogate_escape(encoded))
                        return Failure::invalid_text;
                    return std::string(encoded);
                }
                auto original = decoded.get<std::string>();
                Masker nested{decoded.get_ptr<std::string*>()};
                if (auto error = nested.diagnostic(depth + 1))
                    return *error;
                if (original == *nested.text)
                    return std::string(encoded);
                return decoded.dump();
            });
        if (error)
            return *error;
    }
    if (auto error = replace(Rule::bearer, "[redacted]", Prefix::preserve))
        return *error;
    if (auto error = replace(Rule::assignment, "[redacted]", Prefix::preserve))
        return *error;
    if (auto error = replace(Rule::uri, "[redacted]@", Prefix::preserve))
        return *error;
    return {};
}

std::optional<Failure> Masker::service() {
    if (auto error = replace(Rule::telegram_url, "<redacted>", Prefix::preserve))
        return *error;
    if (auto error = replace(Rule::telegram_token, "bot<redacted>", Prefix::discard))
        return *error;
    if (auto error = replace(Rule::service_bearer, "<redacted>", Prefix::preserve))
        return *error;
    if (auto error = replace(Rule::query, "<redacted>", Prefix::preserve))
        return *error;
    return {};
}
}

ArchiveRedaction redact_service_log(std::string text) {
    Masker mask{&text};
    if (auto error = mask.service())
        return *error;
    return text;
}

ArchiveRedaction redact_archive_text(std::string text) {
    Masker mask{&text};
    if (auto error = mask.diagnostic(0))
        return *error;
    if (auto error = mask.service())
        return *error;
    if (auto error = mask.replace(Rule::pem, "[redacted private key]", Prefix::discard))
        return *error;
    if (auto error = mask.replace(Rule::token, "[redacted credential]", Prefix::discard))
        return *error;
    if (auto error = mask.replace(Rule::header, "[redacted]", Prefix::preserve))
        return *error;
    return text;
}
}
