#pragma once
#include "../include/pal_native/transfer.hpp"
#include "file_read.hpp"
#include "../include/pal_native/storage/scratch_list.hpp"
#include <type_traits>
#include <span>
namespace pal::native_v1::execution::file_text {
using file_read::Array;
using Line = logical::Line;
using Range = logical::Range;
template <class T> using List = storage::ScratchList<T>;
using file_buffer::view;
inline bool append(file_io::Buffer* out, std::string_view value) noexcept {
    return out->append(value.data(), value.size());
}
inline std::array<char, 64> digest(std::string_view value) noexcept {
    edge::digest_detail::Sha256 hash;
    hash.update(interop::octets(value.data()), value.size());
    auto bytes = hash.finish();
    std::array<char, 64> out{};
    constexpr auto digits = "0123456789abcdef";
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        out[2 * i] = digits[bytes[i] >> 4];
        out[2 * i + 1] = digits[bytes[i] & 15];
    }
    return out;
}
inline bool utf8(std::string_view value) noexcept {
    file_commit::Utf8 state;
    for (char byte : value)
        state.consume(static_cast<unsigned char>(byte));
    return state.valid && !state.left;
}
struct Lines {
    List<file_read::Line> values;
    std::size_t bytes = 0;
    bool build(std::string_view text) noexcept {
        bytes = text.size();
        std::size_t begin = 0, cursor = 0, chars = 0;
        while (cursor < bytes) {
            auto point = file_read::point(text.data(), &cursor);
            ++chars;
            if (!file_read::boundary(point))
                continue;
            if (point == 13 && cursor < bytes && text[cursor] == '\n') {
                ++cursor;
                ++chars;
            }
            if (!values.push({begin, cursor, chars}))
                return false;
            begin = cursor;
            chars = 0;
        }
        return begin == bytes || values.push({begin, bytes, chars});
    }
    Line at(std::size_t offset) const noexcept {
        if (!values.size)
            return 1;
        std::size_t first = 0, last = values.size;
        while (first < last) {
            auto middle = first + (last - first) / 2;
            if (offset < values.items()[middle].end)
                last = middle;
            else
                first = middle + 1;
        }
        return static_cast<Line>(std::min(first + 1, values.size));
    }
    Range range(std::string_view text, std::size_t start, std::size_t end) const noexcept {
        start = std::min(start, bytes);
        end = std::clamp(end, start, bytes);
        auto a = at(start), b = end == start ? a : at(end - 1);
        // Consuming a terminator also affects the following logical line.
        if (end > start && static_cast<std::size_t>(b) < values.size &&
            values.items()[static_cast<std::size_t>(b - 1)].end == end) {
            auto cursor = values.items()[static_cast<std::size_t>(b - 1)].begin;
            std::uint32_t last = 0;
            while (cursor < end)
                last = file_read::point(text.data(), &cursor);
            if (file_read::boundary(last))
                ++b;
        }
        return {a, std::max(a, b)};
    }
};
inline std::string_view line(std::string_view text, Lines const* index, std::size_t i) noexcept {
    auto value = index->values.items()[i];
    return text.substr(value.begin, value.end - value.begin);
}
struct Match {
    std::size_t a = 0, b = 0, size = 0;
};
struct Region {
    std::size_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
};
struct Opcode {
    char tag = 0;
    std::size_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
};
// Sequence matching preserves the existing difflib contract: longest matches,
// earliest-position ties, popular-line suppression at >=200 post-image lines,
// adjacent-block coalescing and three-line unified context. All working memory
// is owning, explicitly fallible storage; no Python callback runs in this job.
struct Diff {
    std::string_view before, after, path;
    Lines const* a;
    Lines const* b;
    Array<std::size_t> ids, head, next, count, lengths, stamps;
    List<Match> blocks;
    List<Opcode> codes;
    Diff(std::string_view old_text, std::string_view new_text, std::string_view key,
         Lines const* old_lines, Lines const* new_lines) noexcept
        : before(old_text), after(new_text), path(key), a(old_lines), b(new_lines) {}
    bool index() noexcept {
        const auto an = a->values.size, bn = b->values.size;
        if (an > static_cast<std::size_t>(PTRDIFF_MAX) - bn)
            return false;
        const auto n = an + bn;
        Array<std::size_t> order;
        if (!order.allocate(n) || !ids.allocate(n) || !head.allocate(n) || !count.allocate(n) ||
            !next.allocate(bn) || !lengths.allocate(bn) || !stamps.allocate(bn))
            return false;
        auto text = [this, an](std::size_t i) noexcept {
            return i < an ? line(before, a, i) : line(after, b, i - an);
        };
        for (std::size_t i = 0; i < n; ++i) {
            order.data[i] = i;
            head.data[i] = bn;
            count.data[i] = 0;
        }
        if (n > 1)
            std::sort(order.data.get(), order.data.get() + n,
                      [text](auto i, auto j) noexcept { return text(i) < text(j); });
        std::size_t group = 0;
        for (std::size_t i = 0; i < n; ++i) {
            if (i && text(order.data[i]) != text(order.data[i - 1]))
                ++group;
            ids.data[order.data[i]] = group;
        }
        for (std::size_t j = 0; j < bn; ++j) {
            auto id = ids.data[an + j];
            next.data[j] = head.data[id];
            head.data[id] = j;
            ++count.data[id];
        }
        return true;
    }
    Match longest(Region r) noexcept {
        const auto an = a->values.size, bn = b->values.size;
        for (std::size_t j = 0; j < bn; ++j) {
            lengths.data[j] = 0;
            stamps.data[j] = 0;
        }
        Match best{r.a0, r.b0, 0};
        for (auto i = r.a0; i < r.a1; ++i) {
            auto id = ids.data[i];
            if (bn >= 200 && count.data[id] > bn / 100 + 1)
                continue;
            for (auto j = head.data[id]; j < bn; j = next.data[j]) {
                if (j >= r.b1)
                    continue;
                if (j < r.b0)
                    break;
                const auto k = j > r.b0 && stamps.data[j - 1] == i ? lengths.data[j - 1] + 1 : 1;
                lengths.data[j] = k;
                stamps.data[j] = i + 1;
                Match candidate{i + 1 - k, j + 1 - k, k};
                if (k > best.size || (k == best.size && std::pair(candidate.a, candidate.b) <
                                                            std::pair(best.a, best.b))) {
                    best.a = candidate.a;
                    best.b = candidate.b;
                    best.size = k;
                }
            }
        }
        while (best.a > r.a0 && best.b > r.b0 &&
               ids.data[best.a - 1] == ids.data[an + best.b - 1]) {
            --best.a;
            --best.b;
            ++best.size;
        }
        while (best.a + best.size < r.a1 && best.b + best.size < r.b1 &&
               ids.data[best.a + best.size] == ids.data[an + best.b + best.size])
            ++best.size;
        return best;
    }
    bool match() noexcept {
        List<Region> queue;
        if (!queue.push({0, a->values.size, 0, b->values.size}))
            return false;
        while (queue.size) {
            auto r = queue.items()[queue.size - 1];
            --queue.size;
            auto m = longest(r);
            if (!m.size)
                continue;
            if (!blocks.push(m))
                return false;
            if (r.a0 < m.a && r.b0 < m.b && !queue.push({r.a0, m.a, r.b0, m.b}))
                return false;
            if (m.a + m.size < r.a1 && m.b + m.size < r.b1 &&
                !queue.push({m.a + m.size, r.a1, m.b + m.size, r.b1}))
                return false;
        }
        if (blocks.size > 1)
            std::sort(
                blocks.items().data(), blocks.items().data() + blocks.size,
                [](auto x, auto y) noexcept { return std::pair(x.a, x.b) < std::pair(y.a, y.b); });
        std::size_t n = 0;
        for (std::size_t i = 0; i < blocks.size; ++i) {
            auto m = blocks.items()[i];
            if (n && blocks.items()[n - 1].a + blocks.items()[n - 1].size == m.a &&
                blocks.items()[n - 1].b + blocks.items()[n - 1].size == m.b)
                blocks.items()[n - 1].size += m.size;
            else {
                auto* block = &blocks.items()[n++];
                block->a = m.a;
                block->b = m.b;
                block->size = m.size;
            }
        }
        blocks.size = n;
        if (!blocks.push({a->values.size, b->values.size, 0}))
            return false;
        std::size_t i = 0, j = 0;
        for (std::size_t k = 0; k < blocks.size; ++k) {
            auto m = blocks.items()[k];
            char tag = i < m.a ? (j < m.b ? 'r' : 'd') : (j < m.b ? 'i' : 0);
            if (tag && !codes.push({tag, i, m.a, j, m.b}))
                return false;
            if (m.size && !codes.push({'e', m.a, m.a + m.size, m.b, m.b + m.size}))
                return false;
            i = m.a + m.size;
            j = m.b + m.size;
        }
        return true;
    }
    static bool number(file_io::Buffer* out, std::size_t value) noexcept {
        char text[32];
        auto r = std::to_chars(text, text + sizeof(text), value);
        return out->append(text, static_cast<std::size_t>(r.ptr - text));
    }
    static bool range(file_io::Buffer* out, std::size_t start, std::size_t end) noexcept {
        auto length = end - start;
        if (!number(out, length ? start + 1 : start))
            return false;
        return length == 1 || (append(out, ",") && number(out, length));
    }
    bool group(file_io::Buffer* out, List<Opcode> const* values, bool* started) const noexcept {
        if (!values->size || (values->size == 1 && values->items()[0].tag == 'e'))
            return true;
        if (!*started) {
            if (!append(out, "--- ") || !append(out, path) || !append(out, "\n+++ ") ||
                !append(out, path) || !append(out, "\n"))
                return false;
            *started = true;
        }
        auto first = values->items()[0], last = values->items()[values->size - 1];
        if (!append(out, "@@ -") || !range(out, first.a0, last.a1) || !append(out, " +") ||
            !range(out, first.b0, last.b1) || !append(out, " @@\n"))
            return false;
        auto emit = [out](char prefix, std::string_view text, Lines const* lines, std::size_t lo,
                          std::size_t hi) noexcept {
            for (auto i = lo; i < hi; ++i)
                if (!out->append(&prefix, 1) || !append(out, line(text, lines, i)))
                    return false;
            return true;
        };
        for (std::size_t k = 0; k < values->size; ++k) {
            auto c = values->items()[k];
            if (c.tag == 'e') {
                if (!emit(' ', before, a, c.a0, c.a1))
                    return false;
            } else {
                if (c.tag != 'i' && !emit('-', before, a, c.a0, c.a1))
                    return false;
                if (c.tag != 'd' && !emit('+', after, b, c.b0, c.b1))
                    return false;
            }
        }
        return true;
    }
    bool render(file_io::Buffer* out) noexcept {
        if (!index() || !match())
            return false;
        List<Opcode> current;
        bool started = false;
        for (std::size_t i = 0; i < codes.size; ++i) {
            auto c = codes.items()[i];
            if (i == 0 && c.tag == 'e') {
                c.a0 = std::max(c.a0, c.a1 > 3 ? c.a1 - 3 : 0);
                c.b0 = std::max(c.b0, c.b1 > 3 ? c.b1 - 3 : 0);
            }
            if (i + 1 == codes.size && c.tag == 'e') {
                c.a1 = std::min(c.a1, c.a0 + 3);
                c.b1 = std::min(c.b1, c.b0 + 3);
            }
            if (c.tag == 'e' && c.a1 - c.a0 > 6) {
                if (!current.push({'e', c.a0, c.a0 + 3, c.b0, c.b0 + 3}) ||
                    !group(out, &current, &started))
                    return false;
                current.size = 0;
                c.a0 = c.a1 - 3;
                c.b0 = c.b1 - 3;
            }
            if (!current.push(c))
                return false;
        }
        return group(out, &current, &started);
    }
};
struct Edit {
    file_commit::Bytes old_text, new_text;
    bool all = false, enabled = true;
    Line line_hint = 0;
};
struct Request {
    std::uint64_t mode = 0; // 0: write presentation, 1: exact-edit plan
    std::string path;
    file_commit::Bytes before, after;
    bool full = false;
    logical::Ranges covered;
    std::vector<Edit> edits;
    file_io::Buffer observed;
    bool native_preimage = false;
    std::string_view preimage() const noexcept {
        return native_preimage ? file_buffer::view(&observed) : std::string_view(before.value);
    }
};
enum class Error : std::uint64_t { none, not_found, multiple, partial, overlap, no_change };
struct EditFailure {
    Error error = Error::none;
    std::size_t match_count = 0;
    List<Range> required, current;
    List<std::size_t> conflicts;
};
struct Replacement {
    std::size_t start = 0, end = 0, index = 0;
};
struct Result {
    file_cancellation::Kind cancellation = file_cancellation::Kind::none;
    file_io::Stage stage = file_io::Stage::none;
    int error = 0;
    file_io::Buffer content, patch;
    std::array<char, 64> before_digest{}, after_digest{};
    Line total = 0;
    std::size_t match_count = 0;
    Array<EditFailure> failures;
    List<std::size_t> applied;
    List<Range> standalone, inherited;
};
inline bool merge(List<Range>* values) noexcept {
    if (values->size > 1)
        std::sort(values->items().data(), values->items().data() + values->size);
    std::size_t n = 0;
    for (std::size_t i = 0; i < values->size; ++i) {
        auto [a, b] = values->items()[i];
        if (b < a)
            continue;
        a = std::max(Line{1}, a);
        b = std::max(Line{1}, b);
        if (n && (a <= values->items()[n - 1].second || a - values->items()[n - 1].second == 1))
            values->items()[n - 1].second = std::max(values->items()[n - 1].second, b);
        else {
            auto* range = &values->items()[n++];
            range->first = a;
            range->second = b;
        }
    }
    values->size = n;
    return true;
}
inline bool unique(List<std::size_t>* values, std::size_t value) noexcept {
    for (std::size_t i = 0; i < values->size; ++i)
        if (values->items()[i] == value)
            return true;
    return values->push(value);
}
inline bool offsets(std::string_view text, std::string_view search, List<Replacement>* out,
                    std::size_t index) noexcept {
    if (search.empty())
        return true;
    std::size_t cursor = 0;
    for (;;) {
        auto start = text.find(search, cursor);
        if (start == std::string_view::npos)
            return true;
        if (!out->push({start, start + search.size(), index}))
            return false;
        cursor = start + 1;
    }
}
inline bool authority(Request const* request, logical::Ranges const* coverage,
                      std::string_view after, Lines const* old_lines, Lines const* new_lines,
                      List<Replacement> const* replacements, Result* result) noexcept {
    List<Range> removed, covered;
    std::ptrdiff_t delta = 0;
    for (std::size_t i = 0; i < replacements->size; ++i) {
        auto r = replacements->items()[i];
        if (!removed.push(old_lines->range(request->preimage(), r.start, r.end)))
            return false;
        auto start = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(r.start) + delta);
        auto length = request->edits[r.index].new_text.value.size();
        auto affected = removed.items()[removed.size - 1];
        bool visible =
            request->full || std::any_of(coverage->begin(), coverage->end(), [affected](auto c) {
                return c.first <= affected.first && c.second >= affected.second;
            });
        if (visible && !result->standalone.push(new_lines->range(after, start, start + length)))
            return false;
        delta += static_cast<std::ptrdiff_t>(length) - static_cast<std::ptrdiff_t>(r.end - r.start);
    }
    if (request->full) {
        if (old_lines->values.size && !covered.push({1, static_cast<Line>(old_lines->values.size)}))
            return false;
    } else
        for (auto r : *coverage)
            if (!covered.push(r))
                return false;
    merge(&removed);
    merge(&covered);
    merge(&result->standalone);
    auto inherit = [request, result, old_lines, new_lines, replacements](Line a, Line b) noexcept {
        if (a < 1 || static_cast<std::size_t>(a) > old_lines->values.size)
            return true;
        const auto old = old_lines->values.items()[static_cast<std::size_t>(a - 1)].begin;
        std::ptrdiff_t shift = 0;
        for (std::size_t i = 0; i < replacements->size; ++i) {
            auto r = replacements->items()[i];
            if (r.end > old)
                break;
            shift += static_cast<std::ptrdiff_t>(request->edits[r.index].new_text.value.size()) -
                     static_cast<std::ptrdiff_t>(r.end - r.start);
        }
        auto start =
            new_lines->at(static_cast<std::size_t>(static_cast<std::ptrdiff_t>(old) + shift));
        if (b - a > std::numeric_limits<Line>::max() - start)
            return false;
        return result->inherited.push({start, start + (b - a)});
    };
    for (std::size_t i = 0; i < covered.size; ++i) {
        auto [cursor, end] = covered.items()[i];
        bool exhausted = false;
        for (std::size_t j = 0; j < removed.size; ++j) {
            auto [a, b] = removed.items()[j];
            if (b < cursor || a > end)
                continue;
            if (a > cursor && !inherit(cursor, std::min(end, a - 1)))
                return false;
            if (b >= end) {
                exhausted = true;
                break;
            }
            cursor = std::max(cursor, b + 1);
        }
        if (!exhausted && cursor <= end && !inherit(cursor, end))
            return false;
    }
    return merge(&result->inherited);
}
inline bool edit(Request const* request, logical::Ranges const* coverage, Lines const* old_lines,
                 Result* result) noexcept {
    if (!result->failures.allocate(request->edits.size()))
        return false;
    List<Replacement> matches;
    for (std::size_t i = 0; i < request->edits.size(); ++i) {
        auto const* e = &request->edits[i];
        if (!e->enabled)
            continue;
        List<Replacement> found;
        if (!offsets(request->preimage(), e->old_text.value, &found, i))
            return false;
        auto* failure = &result->failures.data[i];
        failure->match_count = found.size;
        if (!found.size) {
            failure->error = Error::not_found;
            continue;
        }
        if (found.size > 1 && !e->all) {
            failure->error = Error::multiple;
            continue;
        }
        for (std::size_t j = 0; j < found.size; ++j)
            if (!matches.push(found.items()[j]))
                return false;
    }
    if (matches.size > 1)
        std::sort(matches.items().data(), matches.items().data() + matches.size,
                  [](auto a, auto b) noexcept {
                      return std::tuple(a.start, a.end, a.index) <
                             std::tuple(b.start, b.end, b.index);
                  });
    for (std::size_t i = 0; i < matches.size; ++i)
        for (auto j = i + 1; j < matches.size && matches.items()[j].start < matches.items()[i].end;
             ++j) {
            auto a = matches.items()[i].index, b = matches.items()[j].index;
            result->failures.data[a].error = Error::overlap;
            result->failures.data[b].error = Error::overlap;
            if (!unique(&result->failures.data[a].conflicts, b) ||
                !unique(&result->failures.data[b].conflicts, a))
                return false;
        }
    for (std::size_t i = 0; i < result->failures.size; ++i) {
        auto* conflicts = &result->failures.data[i].conflicts;
        if (conflicts->size > 1)
            std::sort(conflicts->items().data(), conflicts->items().data() + conflicts->size);
    }
    auto kept = std::ranges::remove_if(matches.items(), [result](Replacement match) noexcept {
        return result->failures.data[match.index].error != Error::none;
    });
    const auto n = matches.size - static_cast<std::size_t>(kept.size());
    matches.size = n;
    if (!n)
        return true;
    std::size_t cursor = 0;
    for (std::size_t i = 0; i < n; ++i) {
        auto r = matches.items()[i];
        if (!append(&result->content,
                    std::string_view(request->preimage()).substr(cursor, r.start - cursor)) ||
            !append(&result->content, request->edits[r.index].new_text.value))
            return false;
        cursor = r.end;
    }
    if (!append(&result->content, std::string_view(request->preimage()).substr(cursor)))
        return false;
    if (view(&result->content) == request->preimage()) {
        for (std::size_t i = 0; i < n; ++i)
            result->failures.data[matches.items()[i].index].error = Error::no_change;
        result->content.clear();
        return true;
    }
    Lines new_lines;
    if (!new_lines.build(view(&result->content)) ||
        !authority(request, coverage, view(&result->content), old_lines, &new_lines, &matches,
                   result))
        return false;
    result->total = static_cast<Line>(new_lines.values.size);
    result->match_count = n;
    for (std::size_t i = 0; i < n; ++i)
        if (!unique(&result->applied, matches.items()[i].index))
            return false;
    if (result->applied.size > 1)
        std::sort(result->applied.items().data(),
                  result->applied.items().data() + result->applied.size);
    for (std::size_t i = 0; i < request->edits.size(); ++i) {
        auto* f = &result->failures.data[i];
        if (request->edits[i].enabled && f->error == Error::none)
            continue;
        List<Replacement> current;
        if (!offsets(view(&result->content), request->edits[i].old_text.value, &current, i))
            return false;
        for (std::size_t j = 0; j < current.size; ++j)
            if (!f->current.push(new_lines.range(view(&result->content), current.items()[j].start,
                                                 current.items()[j].end)))
                return false;
    }
    Diff diff{request->preimage(), view(&result->content), request->path, old_lines, &new_lines};
    return diff.render(&result->patch);
}
inline bool compute(Request const* request, Result* result,
                    logical::Ranges const* coverage) noexcept {
    bool valid = request->mode <= 1 && utf8(request->preimage()) && utf8(request->after.value);
    for (auto e = request->edits.cbegin(); e != request->edits.cend(); ++e)
        valid &=
            utf8(e->old_text.value) && utf8(e->new_text.value) &&
            (!e->enabled || (!e->old_text.value.empty() && e->old_text.value != e->new_text.value));
    for (auto r = coverage->cbegin(); r != coverage->cend(); ++r)
        valid &= r->first > 0 && r->second >= r->first;
    if (!valid) {
        result->stage = file_io::Stage::invalid;
        result->error = UV_EINVAL;
        return true;
    }
    Lines old_lines;
    if (!old_lines.build(request->preimage()))
        return false;
    std::ranges::copy(digest(request->preimage()), result->before_digest.begin());
    if (request->mode == 1) {
        if (!edit(request, coverage, &old_lines, result))
            return false;
    } else {
        if (!append(&result->content, request->after.value))
            return false;
        Lines new_lines;
        if (!new_lines.build(view(&result->content)))
            return false;
        result->total = static_cast<Line>(new_lines.values.size);
        Diff diff{request->preimage(), view(&result->content), request->path, &old_lines,
                  &new_lines};
        if (!diff.render(&result->patch))
            return false;
    }
    std::ranges::copy(digest(view(&result->content)), result->after_digest.begin());
    return true;
}
inline bool compute(Request const* request, Result* result) noexcept {
    return compute(request, result, &request->covered);
}
}
