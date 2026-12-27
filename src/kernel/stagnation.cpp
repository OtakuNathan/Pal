#include "../include/pal_native/transfer.hpp"
#include "stagnation.hpp"
#include "../include/pal_native/drain.hpp"
#include <algorithm>
#include <utility>
#include <array>
#include <bit>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <cstring>
#include <string_view>
#include <openssl/evp.h>
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
#include "pal_native/prompt_ir.hpp"
#include <charconv>
#include <cmath>
#endif
#if defined(PAL_NATIVE_REQUIRE_STAGNATION_NOEXCEPT) && defined(__cpp_exceptions)
#error "Turn stagnation business code must build without exceptions"
#endif

namespace pal::native_v1::turn_guard {
void DigestContextDeleter::operator()(evp_md_ctx_st* value) const noexcept {
    EVP_MD_CTX_free(value);
}
namespace {
constexpr char hex[] = "0123456789abcdef";
constexpr bool must_escape(unsigned char c) noexcept {
    return c < 0x20 || c >= 0x7f || c == '"' || c == '\\';
}
std::size_t ascii_stop(std::string_view text, std::size_t cursor) noexcept {
    // Do not enter the vector path for short runs between Unicode scalars.
    const auto end = cursor + std::min<std::size_t>(8, text.size() - cursor);
    while (cursor < end && !must_escape(static_cast<unsigned char>(text[cursor])))
        ++cursor;
    if (cursor != end)
        return cursor;
#if defined(__SSE2__)
    // Signed comparison includes high-bit bytes. Every load stays inside the
    // string extent; no ISA-dependent read beyond the admitted text.
    while (text.size() - cursor >= 16) {
        __m128i v;
        std::memcpy(&v, text.data() + cursor, sizeof(v));
        auto reserved =
            _mm_or_si128(_mm_cmpgt_epi8(_mm_set1_epi8(0x20), v),
                         _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8(0x7f)),
                                      _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')),
                                                   _mm_cmpeq_epi8(v, _mm_set1_epi8('\\')))));
        auto mask = static_cast<unsigned>(_mm_movemask_epi8(reserved));
        if (mask)
            return cursor + static_cast<std::size_t>(std::countr_zero(mask));
        cursor += 16;
    }
#endif
    while (cursor < text.size() && !must_escape(static_cast<unsigned char>(text[cursor])))
        ++cursor;
    return cursor;
}

// One reusable EVP context per guard, a bounded stack staging buffer per
// observation. Long unchanged ASCII runs feed the digest directly.
class DigestWriter {
    EVP_MD_CTX* context_;
    std::array<char, 4096> buffer_;
    std::size_t used_ = 0;
    DigestCode code_ = DigestCode::ok;

    void flush() noexcept {
        if (code_ == DigestCode::ok && used_ &&
            EVP_DigestUpdate(context_, buffer_.data(), used_) != 1)
            code_ = DigestCode::unavailable;
        used_ = 0;
    }
    void write(std::string_view bytes) noexcept {
        if (code_ != DigestCode::ok || bytes.empty())
            return;
        if (bytes.size() >= buffer_.size()) {
            flush();
            if (code_ == DigestCode::ok &&
                EVP_DigestUpdate(context_, bytes.data(), bytes.size()) != 1)
                code_ = DigestCode::unavailable;
            return;
        }
        if (bytes.size() > buffer_.size() - used_)
            flush();
        if (code_ != DigestCode::ok)
            return;
        std::memcpy(buffer_.data() + used_, bytes.data(), bytes.size());
        used_ += bytes.size();
    }
    void unicode_escape(std::uint32_t value) noexcept {
        if (buffer_.size() - used_ < 6)
            flush();
        if (code_ != DigestCode::ok)
            return;
        const char encoded[] = {'\\',
                                'u',
                                hex[(value >> 12) & 15],
                                hex[(value >> 8) & 15],
                                hex[(value >> 4) & 15],
                                hex[value & 15]};
        std::memcpy(buffer_.data() + used_, encoded, sizeof(encoded));
        used_ += sizeof(encoded);
    }
    // CPython's ensure_ascii=True also preserves lone surrogate code units.
    // Portal supplies ordinary UTF-8 or its explicit surrogatepass spelling.
    bool scalar(std::string_view text, std::size_t* cursor, std::uint32_t* value) noexcept {
        auto first = static_cast<unsigned char>(text[(*cursor)++]);
        unsigned count;
        std::uint32_t minimum;
        if (first >= 0xc2 && first <= 0xdf) {
            count = 1;
            *value = first & 0x1f;
            minimum = 0x80;
        } else if (first >= 0xe0 && first <= 0xef) {
            count = 2;
            *value = first & 0x0f;
            minimum = 0x800;
        } else if (first >= 0xf0 && first <= 0xf4) {
            count = 3;
            *value = first & 7;
            minimum = 0x10000;
        } else
            return false;
        if (count > text.size() - *cursor)
            return false;
        while (count--) {
            auto next = static_cast<unsigned char>(text[(*cursor)++]);
            if ((next & 0xc0) != 0x80)
                return false;
            *value = (*value << 6) | (next & 0x3f);
        }
        return *value >= minimum && *value <= 0x10ffff;
    }

  public:
    explicit DigestWriter(EVP_MD_CTX* context) noexcept : context_(context) {}
    void begin() noexcept {
        used_ = 0;
        code_ = context_ && EVP_DigestInit_ex(context_, EVP_sha256(), nullptr) == 1
                    ? DigestCode::ok
                    : DigestCode::unavailable;
    }
    void literal(std::string_view text) noexcept {
        write(text);
    }
    void canonical(CanonicalJson const* value) noexcept {
        if (code_ != DigestCode::ok)
            return;
        // This is an opaque authored canonical fragment, not a native JSON DOM.
        // Refuse an empty/non-ASCII/control-bearing fragment before observing.
        if (value->bytes.empty() ||
            !std::all_of(value->bytes.begin(), value->bytes.end(),
                         [](unsigned char c) { return c >= 0x20 && c < 0x7f; })) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        write(value->bytes);
    }
    void quoted(std::string_view text) noexcept {
        write("\"");
        for (std::size_t cursor = 0; cursor < text.size() && code_ == DigestCode::ok;) {
            auto start = cursor;
            cursor = ascii_stop(text, cursor);
            write(text.substr(start, cursor - start));
            if (cursor == text.size())
                break;
            auto c = static_cast<unsigned char>(text[cursor]);
            if (c < 0x80) {
                ++cursor;
                switch (c) {
                case '"':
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
                default:
                    unicode_escape(c);
                    break;
                }
            } else {
                std::uint32_t value;
                if (!scalar(text, &cursor, &value)) {
                    code_ = DigestCode::invalid_text;
                    return;
                }
                if (value <= 0xffff)
                    unicode_escape(value);
                else {
                    value -= 0x10000;
                    unicode_escape(0xd800 | (value >> 10));
                    unicode_escape(0xdc00 | (value & 0x3ff));
                }
            }
        }
        write("\"");
    }
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
    template <class Integer> void integer(Integer value) noexcept {
        char bytes[32];
        auto rendered = std::to_chars(bytes, bytes + sizeof(bytes), value);
        if (rendered.ec != std::errc{}) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        write({bytes, static_cast<std::size_t>(rendered.ptr - bytes)});
    }
    void floating(double value) noexcept {
        if (!std::isfinite(value)) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        if (std::signbit(value))
            write("-");
        if (value == 0) {
            write("0.0");
            return;
        }
        // Shortest round-tripping digits, with Python's fixed/scientific cutoffs.
        char bytes[64];
        auto rendered = std::to_chars(bytes, bytes + sizeof(bytes), std::abs(value),
                                      std::chars_format::scientific);
        if (rendered.ec != std::errc{}) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        std::string_view scientific(bytes, rendered.ptr);
        auto e = scientific.find('e');
        if (e == scientific.npos || e + 2 >= scientific.size()) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        int exponent = 0;
        auto parsed = std::from_chars(bytes + e + 2, rendered.ptr, exponent);
        if (parsed.ec != std::errc{} || parsed.ptr != rendered.ptr) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        if (scientific[e + 1] == '-')
            exponent = -exponent;
        if (exponent < -4 || exponent >= 16) {
            write(scientific);
            return;
        }
        char digits[32];
        std::size_t count = 0;
        for (auto c : scientific.substr(0, e))
            if (c != '.')
                digits[count++] = c;
        std::string_view significant(digits, count);
        if (exponent < 0) {
            write("0.");
            for (int i = -1; i > exponent; --i)
                write("0");
            write(significant);
        } else {
            auto integral = static_cast<std::size_t>(exponent + 1);
            if (integral >= count) {
                write(significant);
                for (auto i = count; i < integral; ++i)
                    write("0");
                write(".0");
            } else {
                write(significant.substr(0, integral));
                write(".");
                write(significant.substr(integral));
            }
        }
    }
    void json(ir::Json const* value, std::vector<std::size_t>* key_order,
              std::size_t depth = 0) noexcept {
        if (code_ != DigestCode::ok)
            return;
        if (depth >= 128) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        if (value->is_string()) {
            quoted(*value->get_ptr<std::string const*>());
            return;
        }
        if (value->is_number_unsigned()) {
            integer(value->get<std::uint64_t>());
            return;
        }
        if (value->is_number_integer()) {
            integer(value->get<std::int64_t>());
            return;
        }
        if (value->is_number_float()) {
            floating(value->get<double>());
            return;
        }
        if (value->is_null()) {
            write("null");
            return;
        }
        if (value->is_boolean()) {
            write(value->get<bool>() ? "true" : "false");
            return;
        }
        if (value->is_array()) {
            write("[");
            bool first = true;
            for (auto child = value->cbegin(); child != value->cend(); ++child) {
                if (!first)
                    write(",");
                first = false;
                json(&*child, key_order, depth + 1);
            }
            write("]");
            return;
        }
        if (!value->is_object()) {
            code_ = DigestCode::invalid_canonical;
            return;
        }
        write("{");
        // IR deliberately preserves wire order. Sort indices, never the owner.
        // Small objects use stack scratch. Large objects share the guard's
        // reusable index buffer; nested objects use disjoint appended spans.
        // Retain only numeric indices, not iterators into an owner or scratch.
        auto const* object = value->get_ptr<ir::Json::object_t const*>();
        std::array<std::size_t, 16> local;
        const auto offset = key_order->size();
        const auto size = object->size();
        const auto large = size > local.size();
        if (large)
            key_order->resize(offset + size);
        auto keys = large ? std::span<std::size_t>(*key_order).subspan(offset, size)
                          : std::span<std::size_t>(local).first(size);
        for (std::size_t i = 0; i < size; ++i)
            keys[i] = i;
        auto members = object->data();
        std::sort(keys.begin(), keys.end(),
                  [members](auto a, auto b) { return members[a].first < members[b].first; });
        for (std::size_t i = 0; i < size && code_ == DigestCode::ok; ++i) {
            if (i)
                write(",");
            // Descendants may grow key_order and invalidate the sorted span.
            // Reacquire its slot by offset after each synchronous descendant.
            auto const* entry = &members[large ? (*key_order)[offset + i] : local[i]];
            quoted(entry->first);
            write(":");
            json(&entry->second, key_order, depth + 1);
        }
        if (large)
            key_order->resize(offset);
        write("}");
    }
#endif
    DigestCode finish(std::string* value) noexcept {
        flush();
        if (code_ != DigestCode::ok)
            return code_;
        std::array<unsigned char, EVP_MAX_MD_SIZE> bytes;
        unsigned size = 0;
        if (EVP_DigestFinal_ex(context_, bytes.data(), &size) != 1 || size != 32)
            return DigestCode::unavailable;
        value->resize(size * 2);
        for (unsigned i = 0; i < size; ++i) {
            (*value)[2 * i] = hex[bytes[i] >> 4];
            (*value)[2 * i + 1] = hex[bytes[i] & 15];
        }
        return DigestCode::ok;
    }
};
DigestCode write_result(DigestWriter* writer, AuthoredResult const* result, Stamp* stamp) noexcept {
    writer->begin();
    if (auto* fields = std::get_if<ResultFields>(result)) {
        writer->literal(fields->ok ? "{\"ok\":true,\"structured\":"
                                   : "{\"ok\":false,\"structured\":");
        writer->canonical(&fields->structured);
        writer->literal(",\"text\":");
        writer->quoted(fields->text);
        writer->literal("}");
    } else
        writer->canonical(&(std::get<CanonicalJson>(*result)));
    return writer->finish(&stamp->fingerprint);
}
template <class Arguments>
DigestCode make_stamp(EVP_MD_CTX* context, std::string_view name, std::string_view provider,
                      Arguments arguments, AuthoredResult const* result, Stamp* stamp) noexcept {
    DigestWriter writer(context);
    writer.begin();
    writer.literal("{\"args\":");
    arguments(&writer);
    writer.literal(",\"provider_id\":");
    writer.quoted(provider);
    writer.literal(",\"tool_name\":");
    writer.quoted(name);
    writer.literal("}");
    if (auto code = writer.finish(&stamp->signature); code != DigestCode::ok)
        return code;
    return write_result(&writer, result, stamp);
}
} // namespace

std::size_t Guard::Window::index(std::size_t offset) const noexcept {
    return next_ >= offset ? next_ - offset : data_.size() - (offset - next_);
}
bool Guard::Window::same(std::size_t left, std::size_t right) const noexcept {
    auto a = index(left), b = index(right);
    return data_[a].signature == data_[b].signature && data_[a].fingerprint == data_[b].fingerprint;
}
Verdict Guard::Window::matched(Kind kind, std::size_t length) const {
    Verdict result{kind, last_repeated(), {}};
    result.matched.reserve(length);
    for (std::size_t offset = length; offset; --offset)
        result.matched.push_back(data_[index(offset)].signature);
    return result;
}
void Guard::Window::append(Stamp stamp) noexcept {
    if (data_.size() < max_) {
        data_.push_back(transfer::move(stamp));
        next_ = data_.size() == max_ ? 0 : data_.size();
    } else {
        data_[next_].signature.assign(std::exchange(stamp.signature, {}));
        data_[next_].fingerprint.assign(transfer::move(stamp).fingerprint);
        next_ = next_ + 1 == max_ ? 0 : next_ + 1;
    }
}
bool Guard::Window::last_repeated() const noexcept {
    return data_.size() >= 2 && same(1, 2);
}
Verdict Guard::Window::evaluate(Policy policy) const noexcept {
    Verdict result;
    result.last_repeated = last_repeated();
    if (data_.size() >= policy.repeat) {
        bool repeated = true;
        for (std::size_t offset = 2; offset <= policy.repeat; ++offset) {
            if (!same(offset, 1)) {
                repeated = false;
                break;
            }
        }
        if (repeated)
            return matched(Kind::repeat, policy.repeat);
    }
    if (data_.size() < policy.oscillation)
        return result;
    const auto n = policy.oscillation;
    // Legacy positive windows shorter than four can be configured. They
    // admit all non-matching observations but the old predicate cannot
    // index the missing ABAB positions on a candidate match. Keep that
    // observable refusal explicit rather than reading outside the window.
    if (n < 4) {
        bool missing_position = n == 2 && data_[index(2)].signature != data_[index(1)].signature;
        if (n == 3)
            missing_position = data_[index(3)].signature == data_[index(1)].signature &&
                               data_[index(3)].signature != data_[index(2)].signature;
        if (missing_position)
            result.kind = Kind::invalid_configuration;
        return result;
    }
    // Preserve the portable predicate, including wider-than-four windows:
    // positions 0/2 and 1/3 match, exactly two distinct signatures over
    // the whole window, and at most two fingerprints.
    const auto first = index(n);
    const auto second = index(n - 1);
    if (data_[first].signature != data_[index(n - 2)].signature ||
        data_[second].signature != data_[index(n - 3)].signature)
        return result;
    std::size_t second_signature_offset = 0, second_fingerprint_offset = 0;
    for (std::size_t offset = n; offset; --offset) {
        const auto stamp = index(offset);
        if (data_[stamp].signature != data_[first].signature) {
            if (!second_signature_offset)
                second_signature_offset = offset;
            else if (data_[index(second_signature_offset)].signature != data_[stamp].signature)
                return result;
        }
        if (data_[stamp].fingerprint != data_[first].fingerprint) {
            if (!second_fingerprint_offset)
                second_fingerprint_offset = offset;
            else if (data_[index(second_fingerprint_offset)].fingerprint !=
                     data_[stamp].fingerprint)
                return result;
        }
    }
    if (!second_signature_offset)
        return result;
    return matched(Kind::oscillation, n);
}
Guard::Guard(Policy policy) noexcept
    : policy_(policy), capacity_(std::max({policy.repeat, policy.oscillation, std::size_t{2}})) {}
bool Guard::valid() const noexcept {
    return policy_.repeat >= 1 && policy_.oscillation >= 1;
}
Verdict Guard::observe(Observation observation) noexcept {
    if (!valid())
        return {Kind::invalid_configuration, false, {}};
    if (observation.stamps.empty())
        return {Kind::ok, repeated(transfer::move(observation).turn), {}};
    auto turn = std::exchange(observation.turn, {});
    auto window = turns_.try_emplace(transfer::move(turn), capacity_).first;
    for (auto stamp : transfer::Drain{transfer::move(observation).stamps})
        window->second.append(transfer::move(stamp));
    return window->second.evaluate(policy_);
}
AuthoredVerdict Guard::observe_authored(AuthoredObservation observation) noexcept {
    if (!digest_)
        digest_.reset(EVP_MD_CTX_new());
    Stamp stamp;
    auto code = make_stamp(
        digest_.get(), observation.tool_name, observation.provider_id,
        [args = &observation.args](DigestWriter* writer) { writer->canonical(args); },
        &observation.result, &stamp);
    return publish(transfer::move(observation).turn, code, transfer::move(stamp));
}
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
AuthoredVerdict Guard::observe_accepted(AcceptedObservation observation) noexcept {
    if (!digest_)
        digest_.reset(EVP_MD_CTX_new());
    Stamp stamp;
    auto result = ir::visit_response_tool_call(
        std::exchange(observation.response, {}), observation.part_index, observation.call_id,
        [this, provider = std::string_view(observation.provider_id), result = &observation.result,
         stamp = &stamp](ir::ToolCall const* call) {
            return make_stamp(
                digest_.get(), call->name, provider,
                [this, call](DigestWriter* writer) {
                    writer->json(&call->arguments, &*key_order_);
                },
                result, stamp);
        });
    // Avoid turning one unusually wide argument tree into unbounded
    // resident high-water storage. Normal large objects reuse the scratch.
    if (key_order_->capacity() > 16384)
        key_order_.emplace();
    if (auto* code = std::get_if<DigestCode>(&result))
        return publish(transfer::move(observation).turn, *code, transfer::move(stamp));
    return {DigestCode::invalid_locator, {}};
}
#endif
AuthoredVerdict Guard::publish(std::string turn, DigestCode code, Stamp stamp) noexcept {
    if (code != DigestCode::ok)
        return {code, {}}; // no window update on digest failure
    if (!valid())
        return {DigestCode::ok, {Kind::invalid_configuration, false, {}}};
    auto window = turns_.try_emplace(transfer::move(turn), capacity_).first;
    window->second.append(transfer::move(stamp));
    return {DigestCode::ok, window->second.evaluate(policy_)};
}
bool Guard::repeated(std::string turn) const noexcept {
    auto it = turns_.find(turn);
    return it != turns_.end() && it->second.last_repeated();
}
void Guard::clear(std::string turn) noexcept {
    turns_.erase(turn);
}
}
