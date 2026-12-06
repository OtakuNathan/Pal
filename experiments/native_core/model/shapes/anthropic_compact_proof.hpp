#pragma once
#include "pal_native/anthropic_cache_evidence.hpp"
#include "wire_json.hpp"
#include "pal_native/upload.hpp"
#include <iterator>
#include <cmath>

namespace pal::native_v1::model::shapes::anthropic_cache {
using model::anthropic_cache::Path;
using model::anthropic_cache::Plan;
using model::anthropic_cache::Root;
using model::anthropic_cache::Ttl;

// The summary is authored from the same raw span facts and selected slots
// that produce the actual marked upload. It contains no materialized L.
struct CompactBoundary {
    Path path;
    Ttl ttl;
    std::string fingerprint;
};
struct CompactBoundaries {
    std::array<std::optional<CompactBoundary>, 4> points;
    bool raw_controls = false;
    std::optional<std::string> session;
};
inline CompactBoundaries compact_boundaries(Plan const& plan, bool raw_controls,
                                            ir::Json const& body) {
    CompactBoundaries result{};
    result.raw_controls = raw_controls;
    if (auto session = body.find("session_id"); session != body.end() && session->is_string())
        result.session = session->get<std::string>();
    std::size_t count = 0;
    for (auto const& point : plan.points) {
        if (!point.span.target)
            continue;
        auto i = std::find_if(
            result.points.begin(), result.points.begin() + static_cast<std::ptrdiff_t>(count),
            [&](auto const& existing) { return existing->path == *point.span.target; });
        CompactBoundary boundary{*point.span.target, point.ttl, point.span.fingerprint};
        if (i == result.points.begin() + static_cast<std::ptrdiff_t>(count))
            result.points[count++] = std::move(boundary);
        else
            *i = std::move(boundary);
    }
    return result;
}
enum class CompactProof { equal, changed, inspect_wire };
inline CompactProof compare_compact_boundaries(CompactBoundaries const& old,
                                               CompactBoundaries const& next) {
    if (old.session != next.session)
        return CompactProof::changed;
    if (old.raw_controls || next.raw_controls)
        return CompactProof::inspect_wire;
    CompactBoundary const* last = nullptr;
    for (auto const& point : old.points)
        if (point && (!last || last->path < point->path))
            last = &*point;
    if (!last)
        return CompactProof::changed;
    for (auto const& point : next.points) {
        if (!point || point->path != last->path)
            continue;
        if (point->ttl != last->ttl)
            return CompactProof::changed;
        // Digest equality proves the canonical raw provider prefix unchanged.
        // A mismatch may still be semantically equal (e.g. numeric spelling).
        return !last->fingerprint.empty() && point->fingerprint == last->fingerprint
                   ? CompactProof::equal
                   : CompactProof::inspect_wire;
    }
    return CompactProof::changed;
}

// Rare cold proof for replay annotations or a different canonical digest.
// Work only on exact authored provider wire; do not call an IR encoder or
// inspect user/tool payload objects as protocol envelopes.
namespace compact_detail {
using Json = nlohmann::json;
struct Location {
    std::uint8_t root;
    std::size_t item;
    std::optional<std::size_t> block;
    bool output = false;
    friend auto operator<=>(Location const&, Location const&) = default;
};
inline constexpr std::array roots{"tools", "system", "messages"};
inline bool has_control(Json const& node) {
    return node.is_object() &&
           (node.contains("cache_control") || node.contains("prompt_cache_breakpoint"));
}
inline Json const* at(Json const& body, Location path) {
    auto row = body.find(roots[path.root]);
    if (row == body.end() || !row->is_array() || path.item >= row->size() ||
        !(*row)[path.item].is_object())
        return nullptr;
    auto const& item = (*row)[path.item];
    if (!path.block)
        return &item;
    auto blocks = item.find(path.output ? "output" : "content");
    if (blocks == item.end() || !blocks->is_array() || *path.block >= blocks->size() ||
        !(*blocks)[*path.block].is_object())
        return nullptr;
    return &(*blocks)[*path.block];
}
inline std::optional<Location> last_marker(Json const& body) {
    std::optional<Location> result;
    for (std::uint8_t root = 0; root < roots.size(); ++root) {
        auto items = body.find(roots[root]);
        if (items == body.end() || !items->is_array())
            continue;
        for (std::size_t i = 0; i < items->size(); ++i) {
            auto const& item = (*items)[i];
            if (!item.is_object())
                continue;
            if (has_control(item))
                result = Location{root, i, {}};
            if (root == 0)
                continue;
            for (bool output : {false, true}) {
                auto blocks = item.find(output ? "output" : "content");
                if (blocks == item.end() || !blocks->is_array())
                    continue;
                for (std::size_t j = 0; j < blocks->size(); ++j) {
                    Location path{root, i, j, output};
                    // Python max uses the numeric path and retains the first tie.
                    if (has_control((*blocks)[j]) &&
                        (!result || result->root < root ||
                         (result->root == root &&
                          (result->item < i ||
                           (result->item == i && (!result->block || *result->block < j))))))
                        result = path;
                }
            }
        }
    }
    return result;
}
// Match Python JSON value equality without the signed/unsigned wrap or
// large-integer rounding in the library's heterogeneous numeric operator==.
inline bool numeric(Json const& value) {
    return value.is_number() || value.is_boolean();
}
inline bool nonnegative_integer(Json const& value) {
    return value.is_boolean() || value.is_number_unsigned() ||
           (value.is_number_integer() && value.get<std::int64_t>() >= 0);
}
inline std::uint64_t unsigned_integer(Json const& value) {
    return value.is_boolean() ? static_cast<std::uint64_t>(value.get<bool>())
                              : value.get<std::uint64_t>();
}
inline bool numeric_equal(Json const& a, Json const& b) {
    if (a.is_number_float() && b.is_number_float())
        return a.get<double>() == b.get<double>();
    if (a.is_number_float() || b.is_number_float()) {
        auto const& integer = a.is_number_float() ? b : a;
        double floating = (a.is_number_float() ? a : b).get<double>();
        if (!std::isfinite(floating) || std::trunc(floating) != floating)
            return false;
        if (nonnegative_integer(integer))
            return floating >= 0. && floating < 0x1p64 &&
                   static_cast<std::uint64_t>(floating) == unsigned_integer(integer);
        return floating >= -0x1p63 && floating < 0. &&
               static_cast<std::int64_t>(floating) == integer.get<std::int64_t>();
    }
    bool positive_a = nonnegative_integer(a), positive_b = nonnegative_integer(b);
    if (positive_a != positive_b)
        return false;
    if (positive_a)
        return unsigned_integer(a) == unsigned_integer(b);
    return a.get<std::int64_t>() == b.get<std::int64_t>();
}
inline bool value_equal(Json const& a, Json const& b) {
    if (numeric(a) && numeric(b))
        return numeric_equal(a, b);
    if (a.type() != b.type())
        return false;
    if (a.is_object()) {
        if (a.size() != b.size())
            return false;
        auto left = a.begin(), right = b.begin();
        for (; left != a.end(); ++left, ++right)
            if (left.key() != right.key() || !value_equal(*left, *right))
                return false;
        return true;
    }
    if (a.is_array()) {
        if (a.size() != b.size())
            return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (!value_equal(a[i], b[i]))
                return false;
        return true;
    }
    return a == b;
}
inline bool same_field(Json const& a, Json const& b, char const* key) {
    auto x = a.find(key), y = b.find(key);
    if (x == a.end())
        return y == b.end() || y->is_null();
    if (y == b.end())
        return x->is_null();
    return value_equal(*x, *y);
}
inline void strip(Json& node) {
    if (!node.is_object())
        return;
    node.erase("cache_control");
    node.erase("prompt_cache_breakpoint");
}
inline bool prefix(Json& body, Location path) {
    if (path.root == 0 || !at(body, path))
        return false;
    strip(body);
    for (auto key : {"prompt_cache_key", "session_id", "prompt_cache_options", "max_tokens",
                     "max_output_tokens", "temperature", "stream"})
        body.erase(key);
    for (std::uint8_t root = 0; root < roots.size(); ++root) {
        auto items = body.find(roots[root]);
        if (items == body.end() || !items->is_array())
            continue;
        for (auto& item : *items) {
            if (!item.is_object())
                continue;
            strip(item);
            if (root == 0)
                continue;
            if (root == 2) {
                auto content = item.find("content");
                if (content != item.end() && content->is_string()) {
                    auto text = std::move(*content);
                    *content = Json::array({{{"type", "text"}, {"text", std::move(text)}}});
                }
            }
            for (auto field : {"content", "output"}) {
                auto blocks = item.find(field);
                if (blocks != item.end() && blocks->is_array())
                    for (auto& block : *blocks)
                        strip(block);
            }
        }
    }
    auto& items = body.at(roots[path.root]);
    items.erase(items.begin() + static_cast<std::ptrdiff_t>(path.item + 1), items.end());
    if (path.block) {
        auto& blocks = items.back().at(path.output ? "output" : "content");
        blocks.erase(blocks.begin() + static_cast<std::ptrdiff_t>(*path.block + 1), blocks.end());
    }
    if (path.root == 1)
        body.erase("messages");
    return true;
}
// The fallback's JSON parser consumes the immutable manifest directly.
// No flattening allocation and no copy of the original sealed bytes.
class ManifestInput {
    std::span<http::UploadChunk const> chunks_;
    std::size_t chunk_ = 0, offset_ = 0;
    void advance_empty() noexcept {
        while (chunk_ < chunks_.size() && offset_ == chunks_[chunk_].bytes().size()) {
            ++chunk_;
            offset_ = 0;
        }
    }

  public:
    using iterator_category = std::input_iterator_tag;
    using value_type = char;
    using difference_type = std::ptrdiff_t;
    using reference = char;
    using pointer = void;
    ManifestInput(std::span<http::UploadChunk const> chunks, std::size_t chunk) noexcept
        : chunks_(chunks), chunk_(chunk) {
        advance_empty();
    }
    char operator*() const noexcept {
        return chunks_[chunk_].bytes()[offset_];
    }
    ManifestInput& operator++() noexcept {
        ++offset_;
        advance_empty();
        return *this;
    }
    ManifestInput operator++(int) noexcept {
        auto copy = *this;
        ++*this;
        return copy;
    }
    friend bool operator==(ManifestInput const& a, ManifestInput const& b) noexcept {
        return a.chunks_.data() == b.chunks_.data() && a.chunk_ == b.chunk_ &&
               a.offset_ == b.offset_;
    }
};
inline ShapeResult<Json> parse(http::ChunkBody const& manifest) {
    for (auto const& chunk : manifest.chunks)
        if (!chunk)
            return invalid_shape_request("Anthropic compact wire extent");
    auto body = Json::parse(ManifestInput(manifest.chunks, 0),
                            ManifestInput(manifest.chunks, manifest.chunks.size()), nullptr, false);
    if (!body.is_object())
        return invalid_shape_request("Anthropic compact wire parse");
    return body;
}
inline bool compare(Json old, Json next) {
    for (auto key : {"prompt_cache_key", "session_id", "prompt_cache_options"})
        if (!same_field(old, next, key))
            return false;
    auto path = last_marker(old);
    if (!path)
        return false;
    auto a = at(old, *path), b = at(next, *path);
    if (!a || !b || !same_field(*a, *b, "cache_control") ||
        !same_field(*a, *b, "prompt_cache_breakpoint"))
        return false;
    return prefix(old, *path) && prefix(next, *path) && value_equal(old, next);
}
} // namespace compact_detail

inline ShapeResult<bool> prove_compact(CompactBoundaries const& old_summary,
                                       CompactBoundaries const& next_summary,
                                       http::ChunkBody const& old_wire,
                                       http::ChunkBody const& next_wire) {
    auto result = compare_compact_boundaries(old_summary, next_summary);
    if (result != CompactProof::inspect_wire)
        return result == CompactProof::equal;
    auto old = compact_detail::parse(old_wire);
    if (auto* error = std::get_if<Failure>(&old))
        return std::move(*error);
    auto next = compact_detail::parse(next_wire);
    if (auto* error = std::get_if<Failure>(&next))
        return std::move(*error);
    return compact_detail::compare(std::move(std::get<0>(old)), std::move(std::get<0>(next)));
}
} // namespace pal::native_v1::model::shapes::anthropic_cache
