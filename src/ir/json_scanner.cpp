#if defined(PAL_NATIVE_REQUIRE_IR_NOEXCEPT) && (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native JSON scanner must compile with exceptions disabled"
#endif
#include "pal_native/json_tokens.hpp"
#include "pal_native/transfer.hpp"
#include <cstring>
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <locale.h>
#include <set>
#include <type_traits>
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define PAL_JSON_X86_SIMD 1
#else
#define PAL_JSON_X86_SIMD 0
#endif

#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)
#include <arm_neon.h>
#define PAL_JSON_NEON 1
#else
#define PAL_JSON_NEON 0
#endif

namespace pal::native_v1::ir {
namespace {
// The grammar consumes a monotonic cursor. The classifiers differ only in
// how they locate lexical landmarks, never in grammar or token ownership.
constexpr bool whitespace(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
constexpr bool special(unsigned char c) noexcept {
    return c < 0x20 || c >= 0x80 || c == '"' || c == '\\';
}
struct Masks {
    std::uint64_t special = 0, nonspace = 0;
};
Masks classify_scalar(std::string_view bytes) noexcept {
    Masks out;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        auto c = static_cast<unsigned char>(bytes[i]);
        out.special |= std::uint64_t(special(c)) << i;
        out.nonspace |= std::uint64_t(!whitespace(c)) << i;
    }
    return out;
}
#if PAL_JSON_X86_SIMD || PAL_JSON_NEON
// Continuations are exactly the union of the next 1/2/3 positions after
// each valid lead. Leave split scalars to Scanner::utf8 on the original
// view. A suspect block must expose every high byte to that same check.
constexpr std::uint64_t utf8_boundaries(std::uint64_t high, std::uint64_t lead, std::uint64_t three,
                                        std::uint64_t four) noexcept {
    const auto cont = high ^ lead;
    // Unmatched initial continuations cannot be silently accepted. In a
    // legal split the preceding scalar check advances past these bytes.
    const auto initial = cont & ~(cont + 1);
    const auto expected = (lead << 1) | (three << 2) | (four << 3);
    if ((cont ^ initial) != expected)
        return high;
    return initial | (lead & (UINT64_MAX << 63)) | (three & (UINT64_MAX << 62)) |
           (four & (UINT64_MAX << 61));
}
#endif
#if PAL_JSON_NEON
// Each comparison lane contributes its own power of two. Three pairwise
// reductions pack 4 x 16 lanes into the cursor's existing 64-bit mask.
template <class Match> inline std::uint64_t neon_bits(uint8x16x4_t data, Match match) noexcept {
    constexpr uint8x16_t weights = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    auto bits = [&](uint8x16_t v) { return vandq_u8(match(v), weights); };
    auto lo = vpaddq_u8(bits(data.val[0]), bits(data.val[1]));
    auto hi = vpaddq_u8(bits(data.val[2]), bits(data.val[3]));
    auto pairs = vpaddq_u8(lo, hi);
    return vget_lane_u64(vreinterpret_u64_u8(vpadd_u8(vget_low_u8(pairs), vget_high_u8(pairs))), 0);
}
Masks classify_neon(std::string_view bytes) noexcept {
    if (bytes.size() != 64)
        return classify_scalar(bytes);
    auto data = vld1q_u8_x4(reinterpret_cast<std::uint8_t const*>(bytes.data()));
    auto reserved = neon_bits(data, [](uint8x16_t v) {
        return vorrq_u8(vcltq_u8(v, vdupq_n_u8(0x20)),
                        vorrq_u8(vceqq_u8(v, vdupq_n_u8('"')), vceqq_u8(v, vdupq_n_u8('\\'))));
    });
    auto spaces = neon_bits(data, [](uint8x16_t v) {
        return vorrq_u8(vorrq_u8(vceqq_u8(v, vdupq_n_u8(32)), vceqq_u8(v, vdupq_n_u8(9))),
                        vorrq_u8(vceqq_u8(v, vdupq_n_u8(10)), vceqq_u8(v, vdupq_n_u8(13))));
    });
    auto high = neon_bits(data, [](uint8x16_t v) { return vcgeq_u8(v, vdupq_n_u8(0x80)); });
    if (high) {
        auto lead = neon_bits(data, [](uint8x16_t v) { return vcgeq_u8(v, vdupq_n_u8(0xc0)); });
        auto three = neon_bits(data, [](uint8x16_t v) { return vcgeq_u8(v, vdupq_n_u8(0xe0)); });
        auto four = neon_bits(data, [](uint8x16_t v) { return vcgeq_u8(v, vdupq_n_u8(0xf0)); });
        reserved |= utf8_boundaries(high, lead, three, four);
        // Keep illegal leads and the four second-byte restricted leads as
        // individual stops. The scalar grammar checks their original bytes.
        reserved |= neon_bits(data, [](uint8x16_t v) {
            auto illegal = vcltq_u8(vsubq_u8(v, vdupq_n_u8(0xc0)), vdupq_n_u8(2));
            auto restricted =
                vorrq_u8(vceqq_u8(v, vdupq_n_u8(0xe0)), vceqq_u8(v, vdupq_n_u8(0xed)));
            return vorrq_u8(vorrq_u8(illegal, restricted),
                            vorrq_u8(vceqq_u8(v, vdupq_n_u8(0xf0)), vcgeq_u8(v, vdupq_n_u8(0xf4))));
        });
    }
    return {reserved, ~spaces};
}
#endif
#if PAL_JSON_X86_SIMD
__attribute__((target("avx2"))) Masks classify_avx2(std::string_view bytes) noexcept {
    // No read past the admitted view, including a frame at a page boundary.
    Masks out;
    const unsigned vectors = static_cast<unsigned>(bytes.size() / 32);
    for (unsigned i = 0; i < vectors; ++i) {
        __m256i v;
        std::memcpy(&v, bytes.data() + i * 32, sizeof v);
        // Signed byte comparison marks both ASCII controls and high-bit bytes.
        auto reserved =
            _mm256_or_si256(_mm256_cmpgt_epi8(_mm256_set1_epi8(0x20), v),
                            _mm256_or_si256(_mm256_cmpeq_epi8(v, _mm256_set1_epi8('"')),
                                            _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\\'))));
        auto spaces =
            _mm256_or_si256(_mm256_or_si256(_mm256_cmpeq_epi8(v, _mm256_set1_epi8(' ')),
                                            _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\t'))),
                            _mm256_or_si256(_mm256_cmpeq_epi8(v, _mm256_set1_epi8('\r')),
                                            _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\n'))));
        out.special |= std::uint64_t(static_cast<std::uint32_t>(_mm256_movemask_epi8(reserved)))
                       << (32 * i);
        out.nonspace |= std::uint64_t(~static_cast<std::uint32_t>(_mm256_movemask_epi8(spaces)))
                        << (32 * i);
    }
    if (vectors < 2) {
        auto tail = classify_scalar(bytes.substr(vectors * 32));
        out.special |= tail.special << (vectors * 32);
        out.nonspace |= tail.nonspace << (vectors * 32);
    }
    return out;
}
__attribute__((target("avx512f,avx512bw"))) inline std::uint64_t
utf8_stops(__m512i v, std::uint64_t high) noexcept {
    const std::uint64_t lead = _mm512_cmpge_epu8_mask(v, _mm512_set1_epi8(char(0xc0)));
    const std::uint64_t three = _mm512_cmpge_epu8_mask(v, _mm512_set1_epi8(char(0xe0)));
    const std::uint64_t four = _mm512_cmpge_epu8_mask(v, _mm512_set1_epi8(char(0xf0)));
    const auto bad_lead = (lead & _mm512_cmplt_epu8_mask(v, _mm512_set1_epi8(char(0xc2)))) |
                          _mm512_cmpgt_epu8_mask(v, _mm512_set1_epi8(char(0xf4)));
    // E0/ED prevent overlong encodings and surrogates. F0/F4 bound
    // four-byte scalars to U+10000..U+10FFFF.
    const std::uint64_t e0 = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(char(0xe0)));
    const std::uint64_t ed = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(char(0xed)));
    const std::uint64_t f0 = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(char(0xf0)));
    const std::uint64_t f4 = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(char(0xf4)));
    const std::uint64_t low_a0 = _mm512_cmplt_epu8_mask(v, _mm512_set1_epi8(char(0xa0)));
    const std::uint64_t low_90 = _mm512_cmplt_epu8_mask(v, _mm512_set1_epi8(char(0x90)));
    if (bad_lead | ((e0 << 1) & low_a0) | ((ed << 1) & ~low_a0) | ((f0 << 1) & low_90) |
        ((f4 << 1) & ~low_90))
        return high;
    return utf8_boundaries(high, lead, three, four);
}
__attribute__((target("avx512f,avx512bw"))) Masks classify_avx512(std::string_view bytes) noexcept {
    const auto valid =
        bytes.size() == 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << bytes.size()) - 1;
    // Masked tail loads need no extra padding or speculative page read.
    auto v = bytes.size() == 64 ? _mm512_loadu_si512(bytes.data())
                                : _mm512_maskz_loadu_epi8(valid, bytes.data());
    auto reserved = _mm512_cmplt_epu8_mask(v, _mm512_set1_epi8(0x20)) |
                    _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('"')) |
                    _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\\'));
    auto spaces = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(' ')) |
                  _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\t')) |
                  _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\r')) |
                  _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8('\n'));
    if (auto high = _mm512_movepi8_mask(v))
        reserved |= utf8_stops(v, high);
    return {reserved & valid, ~spaces & valid};
}
#endif

struct DirectCursor {
    std::string_view input;
    std::size_t string_stop(std::size_t at) const noexcept {
        while (at < input.size() && !special(static_cast<unsigned char>(input[at])))
            ++at;
        return at;
    }
    std::size_t nonspace(std::size_t at) const noexcept {
        while (at < input.size() && whitespace(static_cast<unsigned char>(input[at])))
            ++at;
        return at;
    }
};
// One compressed 64-byte batch per cursor; both string and whitespace
// lookups reuse it. The tail is a bounded scalar batch, not padded read.
template <auto Classify> struct BatchCursor {
    std::string_view input;
    std::size_t base = std::numeric_limits<std::size_t>::max();
    Masks masks{};
    std::size_t locate(std::size_t at, bool in_string) noexcept {
        while (at < input.size()) {
            auto next_base = at & ~std::size_t{63};
            if (base != next_base) {
                base = next_base;
                const auto block =
                    Classify(input.substr(base, std::min<std::size_t>(64, input.size() - base)));
                masks.special = block.special;
                masks.nonspace = block.nonspace;
            }
            auto mask =
                (in_string ? masks.special : masks.nonspace) & (~std::uint64_t{0} << (at - base));
            if (mask)
                return base + static_cast<std::size_t>(std::countr_zero(mask));
            at = base + std::min<std::size_t>(64, input.size() - base);
        }
        return input.size();
    }
    std::size_t string_stop(std::size_t at) noexcept {
        return locate(at, true);
    }
    std::size_t nonspace(std::size_t at) noexcept {
        // Most compact JSON has no space. Avoid a batch lookup in that case.
        return at < input.size() && whitespace(static_cast<unsigned char>(input[at]))
                   ? locate(at, false)
                   : at;
    }
};

constexpr bool digit(char c) noexcept {
    return c >= '0' && c <= '9';
}
constexpr int hex(char c) noexcept {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}
void append_utf8(std::string* out, std::uint32_t value) {
    if (value < 0x80)
        out->push_back(static_cast<char>(value));
    else if (value < 0x800) {
        out->push_back(static_cast<char>(0xc0 | (value >> 6)));
        out->push_back(static_cast<char>(0x80 | (value & 0x3f)));
    } else if (value < 0x10000) {
        out->push_back(static_cast<char>(0xe0 | (value >> 12)));
        out->push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
        out->push_back(static_cast<char>(0x80 | (value & 0x3f)));
    } else {
        out->push_back(static_cast<char>(0xf0 | (value >> 18)));
        out->push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
        out->push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
        out->push_back(static_cast<char>(0x80 | (value & 0x3f)));
    }
}
#if defined(__unix__) || defined(__APPLE__)
// Locale-independent float conversion, including subnormal/underflow
// values. JSON syntax is already validated; this is not another parser.
struct NumericLocale {
    locale_t value = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    ~NumericLocale() {
        if (value)
            freelocale(value);
    }
};
#endif

template <class Cursor, bool Raw = false, bool StrictKeys = false> class Scanner {
    std::string_view input_;
    Cursor cursor_;
    using Sink =
        std::conditional_t<Raw, JsonObjectMembers, lease::access::exclusive_access<JsonTokenSink>>;
    Sink sink_; // raw members or synchronous token callback authority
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
        pos_ = cursor_.nonspace(pos_);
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
    bool hex4(std::uint32_t* value) noexcept {
        if (input_.size() - pos_ < 4)
            return invalid();
        *value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            int d = hex(input_[pos_++]);
            if (d < 0)
                return invalid();
            *value = (*value << 4) | static_cast<unsigned>(d);
        }
        return true;
    }
    bool escape(std::string* out) {
        if (!has())
            return invalid();
        switch (input_[pos_++]) {
        case '"':
            out->push_back('"');
            return true;
        case '\\':
            out->push_back('\\');
            return true;
        case '/':
            out->push_back('/');
            return true;
        case 'b':
            out->push_back('\b');
            return true;
        case 'f':
            out->push_back('\f');
            return true;
        case 'n':
            out->push_back('\n');
            return true;
        case 'r':
            out->push_back('\r');
            return true;
        case 't':
            out->push_back('\t');
            return true;
        case 'u': {
            std::uint32_t value;
            if (!hex4(&value))
                return false;
            if (value >= 0xd800 && value <= 0xdbff) {
                if (!consume('\\') || !consume('u'))
                    return invalid();
                std::uint32_t low;
                if (!hex4(&low))
                    return false;
                if (low < 0xdc00 || low > 0xdfff)
                    return invalid();
                value = 0x10000 + ((value - 0xd800) << 10) + (low - 0xdc00);
            } else if (value >= 0xdc00 && value <= 0xdfff)
                return invalid();
            append_utf8(out, value);
            return true;
        }
        default:
            return invalid();
        }
    }
    bool utf8() noexcept {
        auto lead = static_cast<unsigned char>(input_[pos_]);
        unsigned length = lead >= 0xc2 && lead <= 0xdf   ? 2
                          : lead >= 0xe0 && lead <= 0xef ? 3
                          : lead >= 0xf0 && lead <= 0xf4 ? 4
                                                         : 0;
        if (!length || input_.size() - pos_ < length)
            return invalid();
        auto second = static_cast<unsigned char>(input_[pos_ + 1]);
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
            return invalid();
        for (unsigned i = 1; i < length; ++i)
            if ((static_cast<unsigned char>(input_[pos_ + i]) & 0xc0) != 0x80)
                return invalid();
        pos_ += length;
        return true;
    }
    bool read_string(std::string* out) {
        if (!consume('"'))
            return invalid();
        auto segment = pos_;
        bool escaped = false;
        while (has()) {
            pos_ = cursor_.string_stop(pos_);
            if (!has())
                return invalid();
            auto c = static_cast<unsigned char>(input_[pos_]);
            if (c == '"') {
                auto tail = input_.substr(segment, pos_ - segment);
                if (escaped)
                    out->append(tail);
                else
                    out->assign(tail);
                ++pos_;
                return true;
            }
            if (c == '\\') {
                out->append(input_.substr(segment, pos_ - segment));
                ++pos_;
                if (!escape(out))
                    return false;
                escaped = true;
                segment = pos_;
            } else if (c < 0x20)
                return invalid();
            else if (!utf8())
                return false;
        }
        return invalid();
    }
    bool number() {
        auto start = pos_;
        bool negative = consume('-');
        if (consume('0')) {
            // A subsequent digit remains unconsumed and the grammar rejects it.
        } else {
            if (peek() < '1' || peek() > '9')
                return invalid();
            do {
                ++pos_;
            } while (digit(peek()));
        }
        bool floating = false;
        if (consume('.')) {
            floating = true;
            if (!digit(peek()))
                return invalid();
            do {
                ++pos_;
            } while (digit(peek()));
        }
        if (consume('e') || consume('E')) {
            floating = true;
            if (!consume('+'))
                consume('-');
            if (!digit(peek()))
                return invalid();
            do {
                ++pos_;
            } while (digit(peek()));
        }
        if constexpr (Raw)
            return true;
        else {
            auto text = input_.substr(start, pos_ - start);
            auto end = text.data() + text.size();
            if (!floating) {
                if (negative) {
                    std::int64_t value = 0;
                    auto result = std::from_chars(text.data(), end, value);
                    if (result.ec == std::errc{} && result.ptr == end)
                        return sink_->number_integer(value);
                } else {
                    std::uint64_t value = 0;
                    auto result = std::from_chars(text.data(), end, value);
                    if (result.ec == std::errc{} && result.ptr == end)
                        return sink_->number_unsigned(value);
                }
                // Like the reference lexer, an integer outside the native integer
                // range is a float lexical token; typed sinks refuse its integer form.
            }
            std::string lexical(text);
            double value = 0;
#if defined(__unix__) || defined(__APPLE__)
            static const NumericLocale locale;
            if (!locale.value)
                return fail(ErrorKind::schema, "numeric locale unavailable");
            char* tail = nullptr;
            value = strtod_l(lexical.c_str(), &tail, locale.value);
            if (tail != lexical.data() + lexical.size())
                return invalid();
#else
            auto parsed = std::from_chars(text.data(), end, value, std::chars_format::general);
            if (parsed.ec != std::errc{} || parsed.ptr != end)
                return invalid();
#endif
            if (!std::isfinite(value))
                return invalid();
            return sink_->number_float(value, lexical);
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
            return fail(ErrorKind::limit, "IR JSON depth limit");
        ++pos_;
        if constexpr (!Raw)
            if (!sink_->start_object(std::numeric_limits<std::size_t>::max()))
                return false;
        space();
        if (consume('}'))
            return end_object();
        std::conditional_t<StrictKeys, std::set<std::string, std::less<>>, std::monostate> keys;
        do {
            space();
            std::string key;
            if (!read_string(&key))
                return false;
            if constexpr (StrictKeys)
                if (!keys.insert(key).second)
                    return fail(ErrorKind::schema, "duplicate JSON object member");
            if constexpr (!Raw)
                if (!sink_->key(transfer::move(key)))
                    return false;
            space();
            if (!consume(':'))
                return invalid();
            if constexpr (Raw) {
                space();
                auto start = pos_;
                if (!value(depth + 1))
                    return false;
                if (depth == 0)
                    sink_.push_back(
                        {transfer::move(key), std::string(input_.substr(start, pos_ - start))});
            } else if (!value(depth + 1))
                return false;
            space();
            if (consume('}'))
                return end_object();
        } while (consume(','));
        return invalid();
    }
    bool array(unsigned depth) {
        if (depth >= 128)
            return fail(ErrorKind::limit, "IR JSON depth limit");
        ++pos_;
        if constexpr (!Raw)
            if (!sink_->start_array(std::numeric_limits<std::size_t>::max()))
                return false;
        space();
        if (consume(']'))
            return end_array();
        do {
            if (!value(depth + 1))
                return false;
            space();
            if (consume(']'))
                return end_array();
        } while (consume(','));
        return invalid();
    }
    bool value(unsigned depth) {
        space();
        if (!has() || !node())
            return has() ? false : invalid();
        switch (peek()) {
        case '{':
            return object(depth);
        case '[':
            return array(depth);
        case '"': {
            std::string token;
            if constexpr (Raw)
                return read_string(&token);
            else
                return read_string(&token) && sink_->string(transfer::move(token));
        }
        case 't':
            if constexpr (Raw)
                return literal("true");
            else
                return literal("true") && sink_->boolean(true);
        case 'f':
            if constexpr (Raw)
                return literal("false");
            else
                return literal("false") && sink_->boolean(false);
        case 'n':
            if constexpr (Raw)
                return literal("null");
            else
                return literal("null") && sink_->null();
        default:
            return number();
        }
    }

  public:
    Scanner(std::string_view input, lease::access::exclusive_access<JsonTokenSink> sink)
        requires(!Raw)
        : input_(input), cursor_{input}, sink_(transfer::move(sink)) {}
    explicit Scanner(std::string_view input)
        requires Raw
        : input_(input), cursor_{input} {}
    Status run()
        requires(!Raw)
    {
        if (input_.starts_with("\xef\xbb\xbf"))
            pos_ = 3;
        if (!value(0))
            return failure_.value_or(
                sink_->error().value_or(Error{ErrorKind::syntax, "invalid canonical IR JSON"}));
        space();
        if (has())
            return Error{ErrorKind::syntax, "invalid canonical IR JSON"};
        return sink_->error();
    }
    Result<JsonObjectMembers> members()
        requires Raw
    {
        if (input_.starts_with("\xef\xbb\xbf"))
            pos_ = 3;
        space();
        if (peek() != '{')
            return Error{ErrorKind::schema, "expected JSON object"};
        if (!value(0))
            return failure_.value_or(Error{ErrorKind::syntax, "invalid JSON object"});
        space();
        if (has())
            return Error{ErrorKind::syntax, "invalid JSON object"};
        std::set<std::string, std::less<>> seen;
        for (auto member = sink_.cbegin(); member != sink_.cend(); ++member)
            if (!seen.insert(member->key).second)
                return Error{ErrorKind::schema, "duplicate JSON object member"};
        return std::exchange(sink_, {});
    }
};
}
bool json_scan_available(JsonScanMode mode) noexcept {
    if (mode == JsonScanMode::neon)
        return PAL_JSON_NEON;
#if PAL_JSON_X86_SIMD
    if (mode == JsonScanMode::avx2)
        return __builtin_cpu_supports("avx2");
    if (mode == JsonScanMode::avx512)
        return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw");
#else
    if (mode == JsonScanMode::avx2 || mode == JsonScanMode::avx512)
        return false;
#endif
    return true;
}
Status scan_json(std::string_view input, lease::access::exclusive_access<JsonTokenSink> sink,
                 JsonScanMode mode) {
    if (mode == JsonScanMode::reference)
        return scan_json(input, transfer::move(sink));
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    if (mode == JsonScanMode::automatic) {
        static const auto vector_mode =
            json_scan_available(JsonScanMode::neon)     ? JsonScanMode::neon
            : json_scan_available(JsonScanMode::avx512) ? JsonScanMode::avx512
            : json_scan_available(JsonScanMode::avx2)   ? JsonScanMode::avx2
                                                        : JsonScanMode::scalar;
        mode = input.size() < 64 ? JsonScanMode::scalar : vector_mode;
    }
    if (!json_scan_available(mode))
        return Error{ErrorKind::schema, "requested JSON scanner is unavailable"};
    switch (mode) {
    case JsonScanMode::scalar:
        return Scanner<DirectCursor>(input, transfer::move(sink)).run();
    case JsonScanMode::scalar_batch:
        return Scanner<BatchCursor<classify_scalar>>(input, transfer::move(sink)).run();
#if PAL_JSON_NEON
    case JsonScanMode::neon:
        return Scanner<BatchCursor<classify_neon>>(input, transfer::move(sink)).run();
#endif
#if PAL_JSON_X86_SIMD
    case JsonScanMode::avx2:
        return Scanner<BatchCursor<classify_avx2>>(input, transfer::move(sink)).run();
    case JsonScanMode::avx512:
        return Scanner<BatchCursor<classify_avx512>>(input, transfer::move(sink)).run();
#endif
    default:
        return Error{ErrorKind::schema, "invalid JSON scanner selection"};
    }
}
Result<JsonObjectMembers> split_json_object(std::string_view input) {
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    return Scanner<DirectCursor, true>(input).members();
}
Result<JsonObjectMembers> split_json_object_strict(std::string_view input) {
    if (input.size() > 128 * 1024 * 1024)
        return Error{ErrorKind::limit, "IR JSON byte limit"};
    if (input.find('\0') != input.npos)
        return Error{ErrorKind::syntax, "raw NUL in JSON input"};
    return Scanner<DirectCursor, true, true>(input).members();
}
}
