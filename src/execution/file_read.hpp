#pragma once
#include "file_io.hpp"
#include "logical_state.hpp"
#include "../edge/sha256_core.hpp"
#include <charconv>
#include <string_view>
#define SM_DEF "file_read_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::execution::file_read {
using file_commit::require;
using LineNumber = logical::Line;
struct Flow final : jacquard::FileReadPhase::Machine<Flow> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Flow&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Flow::validate_rulebook());
template <class T> struct Array {
    std::unique_ptr<T[]> data;
    std::size_t size = 0;
    bool allocate(std::size_t count) noexcept {
        if (count >
            static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(T))
            return false;
        if (!count) {
            data.reset();
            size = 0;
            return true;
        }
        std::unique_ptr<T[]> value(new (std::nothrow) T[count]);
        if (!value)
            return false;
        data = std::move(value);
        size = count;
        return true;
    }
    T& operator[](std::size_t i) noexcept {
        return data[i];
    }
    T const& operator[](std::size_t i) const noexcept {
        return data[i];
    }
};
struct Bounds {
    std::string offset, limit;
};
struct Request {
    logical::StoreNumber store;
    file_commit::Bytes path;
    std::string file_key, session, default_offset;
    std::optional<std::set<std::string, std::less<>>> cache_visible, display_visible;
    std::vector<Bounds> blocks;
    bool multi = false, defer = false;
    bool cache_is_display = false; // Registry ingress transfers one exact visibility set.
    bool speculative = false;
};
enum class Failure : std::uint64_t {
    none,
    invalid,
    missing,
    kind,
    io,
    allocation,
    capacity,
    cancelled
};
enum class View : std::uint64_t { rendered, empty, beyond, unchanged };
struct Line {
    std::size_t begin, end, characters;
};
struct Block {
    std::size_t request_index;
    LineNumber start = 0, end = 0;
    bool beyond = false, unchanged = false, truncated = false;
};
struct Source {
    Request request;
    Flow flow;
    Failure failure = Failure::none;
    file_io::Result io;
    std::array<char, 64> digest{};
    Array<Line> lines;
    Array<Block> blocks;
    LineNumber total = 0;
    std::size_t normalized = 0;
    bool bom = false, carriage = false, full = false;
    bool deferred_to_invoke = false;
    Source() = default;
    explicit Source(Request input) noexcept : request(std::move(input)) {}
};
struct Authorization {
    std::uint64_t revision = 0;
    logical::Ranges covered;
    bool invalidate_old = false, remember = false;
};
struct RenderRequest {
    Source source;
    Authorization authorization;
};
struct Result {
    Source source;
    Authorization authorization;
    View view = View::rendered;
    file_io::Buffer text;
    Array<std::array<LineNumber, 7>> spans;
    bool truncated = false;
    Result() = default;
    explicit Result(RenderRequest input) noexcept
        : source(std::move(input.source)), authorization(std::move(input.authorization)) {}
};
inline void fail(Source& source, Failure failure, file_io::Stage stage, int error) noexcept {
    source.failure = failure;
    source.io.stage = stage;
    source.io.error = error;
    source.lines = {};
    source.blocks = {};
    source.normalized = 0;
    if (stage != file_io::Stage::encoding)
        source.io.data = {};
    if (source.flow.state() != Flow::State::Refused)
        require(source.flow.dispatch<Flow::Event::Fail>());
}
inline bool positive(std::string const& text, std::uint64_t& result) noexcept {
    if (text.empty())
        return false;
    result = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9')
            return false;
        const auto digit = static_cast<std::uint64_t>(ch - '0');
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
            result = std::numeric_limits<std::uint64_t>::max();
        else
            result = result * 10 + digit;
    }
    return result > 0;
}
inline std::uint32_t point(char const* bytes, std::size_t& cursor) noexcept {
    auto first = static_cast<unsigned char>(bytes[cursor++]);
    if (first < 0x80)
        return first;
    unsigned count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    std::uint32_t value = first & (count == 1 ? 0x1f : count == 2 ? 0x0f : 0x07);
    while (count--)
        value = (value << 6) | (static_cast<unsigned char>(bytes[cursor++]) & 0x3f);
    return value;
}
inline bool boundary(std::uint32_t value) noexcept {
    return value == 10 || value == 13 || value == 11 || value == 12 || value == 0x1c ||
           value == 0x1d || value == 0x1e || value == 0x85 || value == 0x2028 || value == 0x2029;
}
template <class Sink> inline std::size_t scan(file_io::Buffer const& buffer, Sink sink) noexcept {
    std::size_t count = 0, begin = 0, chars = 0, cursor = 0;
    while (cursor < buffer.size) {
        const auto value = point(buffer.bytes.get(), cursor);
        ++chars;
        if (!boundary(value))
            continue;
        if (value == 13 && cursor < buffer.size && buffer.bytes[cursor] == '\n') {
            ++cursor;
            ++chars;
        }
        sink(count++, Line{begin, cursor, chars});
        begin = cursor;
        chars = 0;
    }
    if (begin < buffer.size)
        sink(count++, Line{begin, buffer.size, chars});
    return count;
}
inline bool plan(Source& source) noexcept {
    auto const& bytes = source.io.data;
    source.bom = bytes.size >= 3 && std::memcmp(bytes.bytes.get(), "\xef\xbb\xbf", 3) == 0;
    source.carriage = bytes.size && std::memchr(bytes.bytes.get(), '\r', bytes.size) != nullptr;
    edge::digest_detail::Sha256 hash;
    hash.update(reinterpret_cast<std::uint8_t const*>(bytes.bytes.get()), bytes.size);
    const auto digest = hash.finish();
    constexpr auto digits = "0123456789abcdef";
    for (std::size_t i = 0; i < digest.size(); ++i) {
        source.digest[2 * i] = digits[digest[i] >> 4];
        source.digest[2 * i + 1] = digits[digest[i] & 15];
    }
    const auto count = scan(bytes, [](std::size_t, Line) noexcept {});
    if (!source.lines.allocate(count) || !source.blocks.allocate(source.request.blocks.size()))
        return false;
    source.total = static_cast<LineNumber>(count);
    (void)scan(bytes, [&](std::size_t i, Line line) noexcept { source.lines[i] = line; });
    std::size_t normal = 0;
    for (auto const& range : source.request.blocks) {
        std::uint64_t start = 0, limit = 0;
        (void)positive(range.offset, start);
        (void)positive(range.limit, limit);
        normal += start <= count;
    }
    source.normalized = normal;
    std::size_t n = 0, skipped = normal;
    for (std::size_t i = 0; i < source.request.blocks.size(); ++i) {
        std::uint64_t start = 0, limit = 0;
        (void)positive(source.request.blocks[i].offset, start);
        (void)positive(source.request.blocks[i].limit, limit);
        if (start > count)
            source.blocks[skipped++] = {i, 0, source.total, true, false, false};
        else {
            const auto end = limit >= count - start + 1 ? count : start + limit - 1;
            source.blocks[n++] = {i,
                                  static_cast<LineNumber>(start),
                                  static_cast<LineNumber>(end),
                                  false,
                                  false,
                                  end < count};
        }
    }
    source.full = count == 0;
    if (normal) {
        Array<std::pair<LineNumber, LineNumber>> ranges;
        if (!ranges.allocate(normal))
            return false;
        for (std::size_t i = 0; i < normal; ++i)
            ranges[i] = {source.blocks[i].start, source.blocks[i].end};
        std::sort(ranges.data.get(), ranges.data.get() + normal);
        LineNumber covered = 0;
        for (std::size_t i = 0; i < normal; ++i) {
            if (covered == source.total)
                break;
            if (ranges[i].first > covered + 1)
                break;
            covered = std::max(covered, ranges[i].second);
        }
        source.full = covered >= source.total;
    }
    return true;
}
inline void observe(Source& source) {
    std::uint64_t number;
    auto const& request = source.request;
    bool valid = request.store.value && !request.session.empty() && !request.file_key.empty() &&
                 positive(request.default_offset, number) && !request.blocks.empty();
    for (auto const& range : request.blocks)
        valid = valid && positive(range.offset, number) && positive(range.limit, number);
    if (!valid || request.path.value.find('\0') != std::string::npos ||
        !file_commit::native_path(request.path.value).is_absolute()) {
        fail(source, Failure::invalid, file_io::Stage::invalid, UV_EINVAL);
        return;
    }
    uv_stat_t info{};
    auto code = file_commit::stat(request.path.value, info);
    if (code == UV_ENOENT || code == UV_ENOTDIR || code == UV_EBADF || code == UV_ELOOP) {
        fail(source, Failure::missing, file_io::Stage::metadata, code);
        return;
    }
    if (code < 0) {
        fail(source, Failure::io, file_io::Stage::metadata, code);
        return;
    }
    if (!file_commit::regular(info)) {
        fail(source, Failure::kind, file_io::Stage::kind, UV_EINVAL);
        return;
    }
    // Avoid retaining large files and pseudo-files with unknown extent.
    // No bytes were read. Only the matching Invoke may launch the scalar read.
    if (request.speculative && (!info.st_size || info.st_size > 1024 * 1024)) {
        source.deferred_to_invoke = true;
        require(source.flow.dispatch<Flow::Event::Fail>());
        return;
    }
    file_io::State io(
        {{std::move(source.request.path.value)}, static_cast<std::uint64_t>(file_io::Mode::read)});
    file_io::read(io);
    source.request.path.value = std::move(io.request.path.value);
    source.io = std::move(io.result);
    if (source.io.stage != file_io::Stage::none) {
        fail(source, Failure::io, source.io.stage, source.io.error);
        return;
    }
    if (!plan(source)) {
        fail(source, Failure::allocation, file_io::Stage::allocation, UV_ENOMEM);
        return;
    }
}
class Text {
  public:
    file_io::Buffer bytes;
    LineNumber characters = 0;
    bool append(std::string_view value) noexcept {
        std::size_t chars = 0;
        for (unsigned char byte : value)
            chars += (byte & 0xc0) != 0x80;
        if (chars > static_cast<std::size_t>(std::numeric_limits<LineNumber>::max() - characters) ||
            !bytes.append(value.data(), value.size()))
            return false;
        characters += static_cast<LineNumber>(chars);
        return true;
    }
    bool number(LineNumber value, bool padding = false) noexcept {
        char digits[32];
        auto result = std::to_chars(digits, digits + sizeof(digits), value);
        auto length = static_cast<std::size_t>(result.ptr - digits);
        if (padding && length < 6 && !append(std::string_view("      ", 6 - length)))
            return false;
        return append({digits, length});
    }
};
inline bool header(Text& out, Block const& block, LineNumber total, bool unchanged) noexcept {
    return out.append("──── lines ") && out.number(block.start) && out.append("-") &&
           out.number(block.end) &&
           (unchanged ? out.append(" unchanged; already delivered ────")
                      : out.append(" of ") && out.number(total) && out.append(" ────"));
}
inline bool render(Result& result) noexcept {
    auto& source = result.source;
    auto const& request = source.request;
    Text out;
    if (source.total == 0) {
        result.view = View::empty;
        if (!out.append("(empty file)"))
            return false;
        result.text = std::move(out.bytes);
        return true;
    }
    if (!source.normalized) {
        result.view = View::beyond;
        if (!out.append("(file has ") || !out.number(source.total) ||
            !out.append(" lines; every requested block starts beyond end of file)"))
            return false;
        result.text = std::move(out.bytes);
        return true;
    }
    bool all = true;
    std::size_t spans = 0;
    for (std::size_t i = 0; i < source.normalized; ++i) {
        auto& block = source.blocks[i];
        block.unchanged =
            std::any_of(result.authorization.covered.begin(), result.authorization.covered.end(),
                        [&](auto const& range) {
                            return range.first <= block.start && range.second >= block.end;
                        });
        all &= block.unchanged;
        if (!block.unchanged || !request.multi) {
            const auto length = static_cast<std::size_t>(block.end - block.start + 1);
            if (length > std::numeric_limits<std::size_t>::max() - spans)
                return false;
            spans += length;
        }
    }
    if (all && source.normalized == source.blocks.size) {
        result.view = View::unchanged;
        if (!out.append(
                "File unchanged; this line range is already available in the current context."))
            return false;
        result.text = std::move(out.bytes);
        return true;
    }
    if (!result.spans.allocate(spans))
        return false;
    if (source.bom && source.blocks[0].start == 1 &&
        !out.append("(UTF-8 BOM present; preserved by read_file/edit_file)\n"))
        return false;
    if (source.carriage &&
        !out.append(
            "(Line endings are preserved between displayed lines. For edit_file, encode CRLF as \\r\\n and bare CR as \\r in JSON strings; omit line numbers and notices from old_string.)\n"))
        return false;
    std::size_t span = 0;
    for (std::size_t b = 0; b < source.normalized; ++b) {
        auto& block = source.blocks[b];
        if (b && !out.append("\n\n"))
            return false;
        if (block.unchanged && request.multi) {
            block.truncated = false;
            if (!header(out, block, source.total, true))
                return false;
            continue;
        }
        if (request.multi && (!header(out, block, source.total, false) || !out.append("\n")))
            return false;
        for (auto line = block.start; line <= block.end; ++line) {
            auto info = source.lines[static_cast<std::size_t>(line - 1)];
            if (line == 1 && source.bom)
                info.begin += 3;
            std::size_t ending = 0;
            auto const* bytes = source.io.data.bytes.get();
            if (info.end > info.begin &&
                (bytes[info.end - 1] == '\n' || bytes[info.end - 1] == '\r')) {
                ending = 1;
                if (info.end - info.begin >= 2 && bytes[info.end - 2] == '\r' &&
                    bytes[info.end - 1] == '\n')
                    ending = 2;
            }
            const auto begin = out.characters;
            if (!out.number(line, true) || !out.append("\t") ||
                !out.append({bytes + info.begin, info.end - info.begin - ending}))
                return false;
            const auto length = out.characters - begin;
            result.spans[span++] = {begin, out.characters, line, line, 0, length, length};
            if (line < block.end && !out.append({bytes + info.end - ending, ending}))
                return false;
        }
        if (block.truncated) {
            result.truncated = true;
            if (!out.append("\n\n... (") || !out.number(source.total - block.end) ||
                !out.append(" more lines below)"))
                return false;
        }
    }
    if (source.normalized < source.blocks.size) {
        if (!out.append("\n\n"))
            return false;
        for (std::size_t b = source.normalized; b < source.blocks.size; ++b) {
            if (b > source.normalized && !out.append("; "))
                return false;
            auto const& block = source.blocks[b];
            if (!out.append("(block starting at line ") ||
                !out.append(request.blocks[block.request_index].offset) ||
                !out.append(" is beyond end of file)"))
                return false;
        }
    }
    result.text = std::move(out.bytes);
    return true;
}
inline logical::Receipt<Authorization> authorize(logical::Store const& store,
                                                 Source const& source) {
    using R = logical::Receipt<Authorization>;
    auto const& request = source.request;
    if (!store.file_session_live(request.session))
        return {logical::Code::retired};
    logical::FileQuery query{request.session, request.file_key,
                             std::string(source.digest.data(), source.digest.size())};
    auto visible = store.file_grant({query, request.display_visible});
    if (visible.code != logical::Code::ok)
        return {visible.code};
    bool cache = visible.value.has_value();
    if (!request.cache_is_display && request.cache_visible != request.display_visible) {
        auto cached = store.file_grant({query, request.cache_visible});
        if (cached.code != logical::Code::ok)
            return {cached.code};
        cache = cached.value.has_value();
    }
    Authorization authorization{store.revision(), visible.value ? std::move(visible.value->covered)
                                                                : logical::Ranges{}};
    if (request.defer && !cache) {
        query.digest.clear();
        auto snapshot = store.file_snapshot(query);
        auto grant = store.file_grant({query, {}});
        const auto observed = std::string_view(source.digest.data(), source.digest.size());
        authorization.invalidate_old =
            (snapshot.value && !snapshot.value->digest.empty() &&
             snapshot.value->digest != observed) ||
            (grant.value && !grant.value->digest.empty() && grant.value->digest != observed);
    }
    authorization.remember = !request.defer && source.full;
    return R{logical::Code::ok, std::move(authorization)};
}
inline logical::Status publish(logical::Store& store, Result const& result) {
    auto const& source = result.source;
    return store.publish_read(result.authorization.revision,
                              {source.request.session, source.request.file_key,
                               std::string(source.digest.data(), source.digest.size())},
                              source.total, result.authorization.invalidate_old,
                              result.authorization.remember);
}
}
