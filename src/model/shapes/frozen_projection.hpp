#pragma once
#include "pal_native/model_types.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include "../closed_input.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <iterator>
#include <span>

namespace pal::native_v1::model::shapes {

// Derived wire bytes never own the history cut. Splices own immutable chunk
// pins, transferred out of a request-local projection. No returned span
// aliases a mutable cache entry.
enum class SpliceKind { array, string };
struct ItemSeam {
    SpliceKind kind;
    std::vector<http::UploadChunk> frozen;
    std::size_t blocks = 0;
    bool nonblank = false;
    std::optional<http::UploadChunk> trailing;
};
// An independently sealed array lane can prepend a mutable wire head
// without rewriting the already sealed chronological body.
struct WireHead {
    ir::Json tail;
    std::vector<http::UploadChunk> prefix;
    std::optional<ItemSeam> first_item;
};
struct WireSplice {
    std::string_view field; // static shape field
    SpliceKind kind;
    std::vector<http::UploadChunk> prefix;
    std::optional<ItemSeam> first_item;
    std::optional<WireHead> head;
};
inline ShapeResult<http::UploadChunk> seal_bytes(WireStorage& storage, std::string bytes) {
    auto sealed = storage.seal(std::move(bytes));
    if (!sealed)
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "wire storage refused to seal chunk");
    return sealed;
}

// The existing UploadChunks are the pin inventory. Only the last packed
// block can grow; earlier entries are never copied, moved or re-addressed.
inline constexpr std::size_t wire_prefix_block_limit = 4 * 1024 * 1024;
struct CappedWireLane {
    std::shared_ptr<http::UploadArena> tail;
    std::size_t packed = 0;
    explicit operator bool() const noexcept {
        return bool(tail);
    }
};
struct PackedWireSuffix {
    std::size_t first;
    std::shared_ptr<http::UploadArena> tail;
    std::vector<http::UploadChunk> blocks;
};

inline ShapeResult<std::optional<PackedWireSuffix>>
pack_frozen_run(WireStorage& storage, CappedWireLane const& lane,
                std::span<http::UploadChunk const> parts,
                std::size_t ceiling = wire_prefix_block_limit) {
    if (ceiling < 4 || lane.packed > parts.size())
        return invalid_shape_request("invalid capped wire prefix extent");
    if (lane.packed == parts.size())
        return std::optional<PackedWireSuffix>{};
    constexpr std::size_t initial = 256 * 1024;
    const auto start = lane.packed;
    const bool extend =
        start && lane.tail && lane.tail->used() < ceiling && lane.tail->extends(parts[start - 1]);
    const auto first = extend ? start - 1 : start;
    std::size_t total = 0;
    for (auto const& part : parts.subspan(first)) {
        if (!part || part.bytes().size() > std::numeric_limits<std::size_t>::max() - total)
            return invalid_shape_request("capped wire prefix extent");
        total += part.bytes().size();
    }
    if (!total)
        return std::optional<PackedWireSuffix>{};
    PackedWireSuffix result{first, {}, {}};
    std::size_t at = first, offset = 0, remaining = total;
    auto tail = lane.tail;
    http::UploadChunk const* prefix = nullptr;
    if (extend && (total <= tail->capacity() || tail->capacity() >= ceiling)) {
        prefix = &parts[at++];
        remaining -= prefix->bytes().size();
    } else {
        const auto previous = tail ? std::min(ceiling, tail->capacity()) : 0;
        const auto geometric = previous ? previous + std::min(previous, ceiling - previous)
                                        : std::min(initial, ceiling);
        tail = storage.reserve_upload(std::min(ceiling, std::max(geometric, remaining)));
        if (!tail)
            return std::optional<PackedWireSuffix>{};
    }
    std::vector<http::UploadChunk> pieces;
    while (remaining) {
        if (!tail) {
            // The previous block reached the ceiling (or had only enough
            // slack for part of a code point). Do not touch its backing again.
            tail = storage.reserve_upload(ceiling);
            if (!tail)
                return std::optional<PackedWireSuffix>{};
        }
        const auto available = tail->capacity() - tail->used();
        auto room = available;
        pieces.clear();
        while (room && at < parts.size()) {
            auto const& source = parts[at];
            auto bytes = source.bytes();
            if (offset == bytes.size()) {
                ++at;
                offset = 0;
                continue;
            }
            auto n = std::min(room, bytes.size() - offset);
            if (source.utf8_proved() && n < bytes.size() - offset) {
                // Each packed block remains independently valid UTF-8.
                while (n && (static_cast<unsigned char>(bytes[offset + n]) & 0xc0) == 0x80)
                    --n;
                if (!n)
                    break;
            }
            auto slice = source.slice(offset, n);
            if (!slice)
                return invalid_shape_request("capped wire slice refused");
            pieces.push_back(std::move(*slice));
            room -= n;
            remaining -= n;
            offset += n;
            if (offset == bytes.size()) {
                ++at;
                offset = 0;
            }
        }
        auto packed = pieces.empty() && prefix ? *prefix : tail->append(pieces, prefix);
        if (!packed || (pieces.empty() && !prefix))
            return invalid_shape_request("capped wire append refused");
        result.blocks.push_back(std::move(packed));
        result.tail = std::move(tail);
        prefix = nullptr;
    }
    if (result.blocks.empty())
        return std::optional<PackedWireSuffix>{};
    return std::optional<PackedWireSuffix>(std::move(result));
}

inline void commit_wire_suffix(CappedWireLane& lane, std::vector<http::UploadChunk>& chunks,
                               std::size_t end, PackedWireSuffix packed) {
    auto where = chunks.erase(chunks.begin() + packed.first, chunks.begin() + end);
    chunks.insert(where, std::make_move_iterator(packed.blocks.begin()),
                  std::make_move_iterator(packed.blocks.end()));
    lane.packed = packed.first + packed.blocks.size();
    lane.tail = std::move(packed.tail);
}

inline ShapeStatus pack_closed_wire_lane(WireStorage& storage, CappedWireLane& lane,
                                         std::vector<http::UploadChunk>& chunks,
                                         bool pack_single = false) {
    // Preserve the shapes that deliberately preallocate even a one-piece lane.
    if (chunks.empty() || (!pack_single && !lane && chunks.size() == 1 &&
                           chunks.front().bytes().size() <= wire_prefix_block_limit))
        return {};
    auto result = pack_frozen_run(storage, lane, chunks);
    if (auto* error = std::get_if<Failure>(&result))
        return std::move(*error);
    if (auto& packed = std::get<std::optional<PackedWireSuffix>>(result))
        commit_wire_suffix(lane, chunks, chunks.size(), std::move(*packed));
    return {};
}

// Optional root edit coordinates. The writer isolates just these small
// boundaries while sealing ordinary fields once. Coordinates refer to
// the immutable manifest returned by finish, never to mutable JSON.
struct RootWireEdits {
    std::string_view number_field, array_field, omit_field;
    std::optional<std::size_t> number_chunk, array_end_chunk, omitted_chunk;
    bool array_nonempty = false;
    std::string_view replace_field{};
    std::optional<std::size_t> replaced_chunk{};
};

// A synchronous, request-local builder. The first refusal is retained and
// explicitly returned by finish; no partial manifest can be published.
class WireWriter {
    lease::access::exclusive_access<WireStorage> storage_;
    std::string pending_;
    std::vector<http::UploadChunk> chunks_;
    ShapeStatus failed_;
    void reject(Failure value) {
        if (!failed_)
            failed_.emplace(std::move(value));
    }
    void key(std::string_view name) {
        json(ir::Json(std::string(name)));
        text(":");
    }

  public:
    explicit WireWriter(lease::access::exclusive_access<WireStorage> storage)
        : storage_(std::move(storage)) {}
    void text(std::string_view value) {
        if (!failed_)
            pending_.append(value);
    }
    void json(ir::Json const& value) {
        if (failed_)
            return;
        auto encoded = dump_wire(value);
        if (auto* error = std::get_if<Failure>(&encoded))
            reject(std::move(*error));
        else
            pending_ += std::get<0>(encoded);
    }
    void flush() {
        if (failed_ || pending_.empty())
            return;
        auto sealed = storage_.write([bytes = std::move(pending_)](WireStorage& storage) mutable {
            return seal_bytes(storage, std::move(bytes));
        });
        if (auto* error = std::get_if<Failure>(&sealed))
            reject(std::move(*error));
        else
            chunks_.push_back(std::move(std::get<0>(sealed)));
        pending_.clear();
    }
    void existing(std::vector<http::UploadChunk> const& refs) {
        if (failed_ || refs.empty())
            return;
        flush();
        if (!failed_)
            chunks_.insert(chunks_.end(), refs.begin(), refs.end());
    }
    void existing(http::UploadChunk const& ref) {
        if (failed_)
            return;
        flush();
        if (!failed_)
            chunks_.push_back(ref);
    }
    void string_value(ir::Json const& tail, std::vector<http::UploadChunk> const& prefix,
                      std::optional<http::UploadChunk> const& trailing = {}) {
        if (failed_)
            return;
        if (!tail.is_string()) {
            reject(invalid_shape_request("wire string splice type"));
            return;
        }
        auto encoded = dump_wire(tail);
        if (auto* error = std::get_if<Failure>(&encoded)) {
            reject(std::move(*error));
            return;
        }
        auto suffix = std::move(std::get<0>(encoded));
        text("\"");
        existing(prefix);
        if (!failed_)
            pending_.append(suffix, 1, suffix.size() - 2);
        if (trailing)
            existing(*trailing);
        text("\"");
    }
    // A seam is a synchronous borrow of a request-owned pin inventory only.
    void item(ir::Json const& value, ItemSeam const* seam = nullptr) {
        if (failed_)
            return;
        if (!seam || (seam->frozen.empty() && !seam->trailing)) {
            json(value);
            return;
        }
        if (!value.is_object() || !value.contains("content")) {
            reject(invalid_shape_request("missing wire seam field"));
            return;
        }
        text("{");
        bool first = true;
        for (auto it = value.begin(); it != value.end() && !failed_; ++it) {
            if (!first)
                text(",");
            first = false;
            key(it.key());
            if (it.key() != "content")
                json(*it);
            else if (seam->kind == SpliceKind::array)
                array_value(*it, seam->frozen);
            else
                string_value(*it, seam->frozen, seam->trailing);
        }
        text("}");
    }
    bool array_items(ir::Json const& tail, std::vector<http::UploadChunk> const& prefix,
                     ItemSeam const* seam, bool preceding) {
        if (failed_)
            return preceding;
        if (!tail.is_array()) {
            reject(invalid_shape_request("wire array splice type"));
            return preceding;
        }
        if (seam && tail.empty()) {
            reject(invalid_shape_request("missing wire seam item"));
            return preceding;
        }
        if (!prefix.empty()) {
            if (preceding)
                text(",");
            existing(prefix);
            preceding = true;
        }
        for (std::size_t i = 0; i < tail.size() && !failed_; ++i) {
            if (preceding)
                text(",");
            item(tail[i], i == 0 ? seam : nullptr);
            preceding = true;
        }
        return preceding;
    }
    void array_value(ir::Json const& tail, std::vector<http::UploadChunk> const& prefix,
                     ItemSeam const* seam = nullptr, WireHead const* head = nullptr,
                     RootWireEdits* edit = nullptr) {
        text("[");
        bool preceding =
            head && array_items(head->tail, head->prefix,
                                head->first_item ? &*head->first_item : nullptr, false);
        preceding = array_items(tail, prefix, seam, preceding);
        if (edit) {
            flush();
            edit->array_end_chunk = chunks_.size();
            edit->array_nonempty = preceding;
        }
        text("]");
    }
    void root(ir::Json const& value, std::span<WireSplice const> splices,
              RootWireEdits* edit = nullptr) {
        if (!value.is_object()) {
            reject(invalid_shape_request("wire root must be object"));
            return;
        }
        for (auto const& splice : splices)
            if ((!splice.prefix.empty() || splice.first_item || splice.head) &&
                !value.contains(splice.field)) {
                reject(invalid_shape_request("missing frozen wire field"));
                return;
            }
        text("{");
        bool first = true;
        for (auto it = value.begin(); it != value.end() && !failed_; ++it) {
            bool omit = edit && it.key() == edit->omit_field;
            if (omit) {
                if (first) {
                    reject(invalid_shape_request("wire edit cannot omit first root field"));
                    return;
                }
                flush();
                edit->omitted_chunk = chunks_.size();
            }
            if (!first)
                text(",");
            first = false;
            key(it.key());
            auto found = std::find_if(splices.begin(), splices.end(),
                                      [&](auto const& s) { return s.field == it.key(); });
            if (edit && it.key() == edit->number_field) {
                if (!it->is_number_integer() || found != splices.end()) {
                    reject(invalid_shape_request("wire numeric edit field"));
                    return;
                }
                flush();
                edit->number_chunk = chunks_.size();
                json(*it);
                flush();
            } else if (edit && !edit->replace_field.empty() && it.key() == edit->replace_field) {
                if (found != splices.end()) {
                    reject(invalid_shape_request("wire replacement cannot edit a spliced field"));
                    return;
                }
                flush();
                edit->replaced_chunk = chunks_.size();
                json(*it);
                flush();
            } else if (edit && it.key() == edit->array_field) {
                if (found == splices.end())
                    array_value(*it, {}, nullptr, nullptr, edit);
                else if (found->kind == SpliceKind::array)
                    array_value(*it, found->prefix,
                                found->first_item ? &*found->first_item : nullptr,
                                found->head ? &*found->head : nullptr, edit);
                else {
                    reject(invalid_shape_request("wire array edit field"));
                    return;
                }
            } else if (found == splices.end() ||
                       (found->prefix.empty() && !found->first_item && !found->head))
                json(*it);
            else if (found->kind == SpliceKind::array)
                array_value(*it, found->prefix, found->first_item ? &*found->first_item : nullptr,
                            found->head ? &*found->head : nullptr);
            else
                string_value(*it, found->prefix);
            if (omit)
                flush();
        }
        text("}");
    }
    ShapeResult<std::vector<http::UploadChunk>> finish() && {
        flush();
        // The consumed writer must return its authority before the caller
        // edits the assembled request or seals its keepalive companion.
        [[maybe_unused]] auto released = std::move(storage_);
        if (failed_)
            return std::move(*failed_);
        return std::move(chunks_);
    }
};

inline ShapeStatus freeze_array_values(std::vector<http::UploadChunk>& out,
                                       std::size_t& frozen_count, ir::Json const& values,
                                       std::size_t count, WireStorage& storage) {
    if (!count)
        return {};
    if (!values.is_array() || count > values.size() ||
        count > std::numeric_limits<std::size_t>::max() - frozen_count)
        return invalid_shape_request("wire item count overflow");
    auto* observer = dynamic_cast<IndexedWireStorage*>(&storage);
    std::vector<std::size_t> ends;
    if (observer)
        ends.reserve(count);
    std::string bytes;
    for (std::size_t i = 0; i < count; ++i) {
        if (frozen_count || i)
            bytes.push_back(',');
        auto encoded = dump_wire(values[i]);
        if (auto* error = std::get_if<Failure>(&encoded))
            return std::move(*error);
        bytes += std::get<0>(encoded);
        if (observer)
            ends.push_back(bytes.size());
    }
    auto sealed = seal_bytes(storage, std::move(bytes));
    if (auto* error = std::get_if<Failure>(&sealed))
        return std::move(*error);
    out.push_back(std::move(std::get<0>(sealed)));
    if (observer)
        observer->closed_run(out.back(), std::move(ends));
    frozen_count += count;
    return {};
}
// Python's string merge uses Unicode whitespace. Only trim a validated
// scalar at the boundary; malformed bytes are retained for the ordinary
// typed wire validator. Neither operation scans the interior of the text.
inline bool seam_whitespace(std::string_view scalar) noexcept {
    if (!ir::valid_utf8(scalar))
        return false;
    std::size_t pos = 0;
    return !scalar.empty() && utf8::consume_whitespace(scalar, pos) && pos == scalar.size();
}
inline std::size_t seam_trim_begin(std::string_view value) noexcept {
    std::size_t begin = 0;
    while (begin < value.size()) {
        auto next = begin + 1;
        while (next < value.size() && (static_cast<unsigned char>(value[next]) & 0xc0) == 0x80)
            ++next;
        if (!seam_whitespace(value.substr(begin, next - begin)))
            break;
        begin = next;
    }
    return begin;
}
inline std::size_t seam_trim_end(std::string_view value) noexcept {
    auto end = value.size();
    while (end) {
        auto start = end - 1;
        while (start && (static_cast<unsigned char>(value[start]) & 0xc0) == 0x80)
            --start;
        if (!seam_whitespace(value.substr(start, end - start)))
            break;
        end = start;
    }
    return end;
}
inline ShapeResult<http::UploadChunk> seal_string_content(WireStorage& storage,
                                                          std::string_view text) {
    auto encoded = dump_wire(ir::Json(std::string(text)));
    if (auto* error = std::get_if<Failure>(&encoded))
        return std::move(*error);
    auto value = std::move(std::get<0>(encoded));
    return seal_bytes(storage, value.substr(1, value.size() - 2));
}
struct WireArray {
    using Seam = ItemSeam;
    std::vector<http::UploadChunk> frozen;
    std::size_t frozen_items = 0;
    ir::Json tail = ir::Json::array();
    std::optional<Seam> seam;
    bool empty() const noexcept {
        return !frozen_items && tail.empty();
    }
    bool sealed() const noexcept {
        return frozen_items || seam.has_value();
    }

    // Mutate only an uncommitted candidate; the caller discards it on failure.
    ShapeStatus freeze(WireStorage& storage, bool keep_last = false, bool string_seam = false) {
        if (!tail.is_array())
            return invalid_shape_request("wire array tail type");
        auto count = tail.size() - (keep_last && !tail.empty() ? 1 : 0);
        if (count) {
            if (count > std::numeric_limits<std::size_t>::max() - frozen_items)
                return invalid_shape_request("wire item count overflow");
            if (!seam) {
                if (auto error = freeze_array_values(frozen, frozen_items, tail, count, storage))
                    return error;
            } else {
                WireWriter writer(lease::access::make_rw(storage));
                for (std::size_t i = 0; i < count; ++i) {
                    if (frozen_items || i)
                        writer.text(",");
                    writer.item(tail[i], i == 0 ? &*seam : nullptr);
                }
                auto pieces = std::move(writer).finish();
                if (auto* error = std::get_if<Failure>(&pieces))
                    return std::move(*error);
                auto refs = std::move(std::get<0>(pieces));
                frozen.insert(frozen.end(), std::make_move_iterator(refs.begin()),
                              std::make_move_iterator(refs.end()));
                frozen_items += count;
            }
            seam.reset();
        }
        if (!keep_last || tail.empty()) {
            tail = ir::Json::array();
            seam.reset();
            return {};
        }
        auto last = std::move(tail.back());
        tail = ir::Json::array();
        if (last.contains("content") && last.at("content").is_array()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::array, {}, 0, false, {}});
            if (seam->kind != SpliceKind::array)
                return invalid_shape_request("wire seam changed kind");
            auto& content = last.at("content");
            if (auto error = freeze_array_values(seam->frozen, seam->blocks, content,
                                                 content.size(), storage))
                return error;
            content = ir::Json::array();
        } else if (string_seam && last.contains("content") && last.at("content").is_string()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::string, {}, 0, false, {}});
            if (seam->kind != SpliceKind::string)
                return invalid_shape_request("wire seam changed kind");
            auto& content = last.at("content").get_ref<std::string&>();
            if (!content.empty()) {
                if (seam->trailing)
                    return invalid_shape_request("untrimmed system seam changed");
                auto end = seam_trim_end(content);
                auto length = end ? end : (seam->nonblank ? 0 : content.size());
                if (length) {
                    auto sealed =
                        seal_string_content(storage, std::string_view(content).substr(0, length));
                    if (auto* error = std::get_if<Failure>(&sealed))
                        return std::move(*error);
                    seam->frozen.push_back(std::move(std::get<0>(sealed)));
                }
                if (length < content.size()) {
                    auto sealed =
                        seal_string_content(storage, std::string_view(content).substr(length));
                    if (auto* error = std::get_if<Failure>(&sealed))
                        return std::move(*error);
                    seam->trailing = std::move(std::get<0>(sealed));
                }
                if (end)
                    seam->nonblank = true;
                content.clear();
            }
        } else
            seam.reset();
        tail.push_back(std::move(last));
        return {};
    }
    WireSplice take_splice(std::string_view field) && noexcept {
        return {field, SpliceKind::array, std::move(frozen), std::move(seam), {}};
    }
    WireHead take_head() && noexcept {
        return {std::move(tail), std::move(frozen), std::move(seam)};
    }
};
struct WireString {
    std::vector<http::UploadChunk> frozen;
    std::string tail;
    bool seen = false;
    bool empty() const noexcept {
        return !seen;
    }
    void append(std::string_view value) {
        if (seen)
            tail += "\n\n";
        tail.append(value);
        seen = true;
    }
    ShapeStatus freeze(WireStorage& storage) {
        if (tail.empty())
            return {};
        auto sealed = seal_string_content(storage, tail);
        if (auto* error = std::get_if<Failure>(&sealed))
            return std::move(*error);
        frozen.push_back(std::move(std::get<0>(sealed)));
        tail.clear();
        return {};
    }
    WireSplice take_splice(std::string_view field) && noexcept {
        return {field, SpliceKind::string, std::move(frozen), {}, {}};
    }
};
inline ShapeResult<http::ChunkBody>
assemble_wire(ir::Json const& root, std::span<WireSplice const> splices, WireStorage& storage) {
    WireWriter writer(lease::access::make_rw(storage));
    writer.root(root, splices);
    auto chunks = std::move(writer).finish();
    if (auto* error = std::get_if<Failure>(&chunks))
        return std::move(*error);
    return http::ChunkBody{std::move(std::get<0>(chunks))};
}

// A provider counter whose schema differs from the generation projection
// may need a complete native value projection. Take immutable batch pins;
// do not flatten or serialize a Python-owned L history.
enum class ProjectionPurpose {
    ordinary,
    compact_markers,
    raw_marker_auxiliary,
    anthropic_economic
};
template <class Converter>
auto projection_state(ir::Request const& request, bool omit_updates,
                      ProjectionPurpose purpose = ProjectionPurpose::ordinary) {
    if constexpr (requires { Converter::projection_state(request, omit_updates, purpose); })
        return Converter::projection_state(request, omit_updates, purpose);
    else if constexpr (requires { Converter::projection_state(request, omit_updates); })
        return Converter::projection_state(request, omit_updates);
    else
        return typename Converter::ProjectionState{};
}
template <class Converter> auto projection_key(ir::Request const& request) {
    if constexpr (requires { Converter::projection_key(request); })
        return Converter::projection_key(request);
    else
        return std::monostate{};
}
template <class Converter, class State>
ShapeStatus freeze_projection(State& state, WireStorage& storage, bool committed_left) {
    if constexpr (requires { Converter::freeze_projection(state, storage, committed_left); })
        return Converter::freeze_projection(state, storage, committed_left);
    else
        return Converter::freeze_projection(state, storage);
}
template <class Converter, class Finalize>
ShapeResult<ir::Json>
compose_projection_with(EndpointConfig const& config, ir::Request const& request, bool omit_updates,
                        Finalize&& finalize,
                        ProjectionPurpose purpose = ProjectionPurpose::ordinary) {
    auto state = projection_state<Converter>(request, omit_updates, purpose);
    std::vector<ir::FrozenLeftRef> chain;
    for (auto left = request.left; left;
         left = left->read([](ir::FrozenLeftData const& data) { return data.parent; }))
        chain.push_back(left);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        auto batch = (*it)->read([](ir::FrozenLeftData const& data) { return data.segment; });
        if (auto error = validate_messages(config, batch, Converter::features))
            return std::move(*error);
        if (auto error = Converter::append_projection(config, state, batch))
            return std::move(*error);
    }
    if (request.frozen_input)
        for (auto const& slice : request.frozen_input->slices()) {
            if (auto error = validate_messages(config, slice.messages(), Converter::features))
                return std::move(*error);
            if (auto error = Converter::append_projection(config, state, slice.messages()))
                return std::move(*error);
        }
    if (request.active_input)
        for (auto const& slice : request.active_input->slices()) {
            if (auto error = validate_messages(config, slice.messages(), Converter::features))
                return std::move(*error);
            if (auto error = Converter::append_projection(config, state, slice.messages()))
                return std::move(*error);
        }
    if (auto error = Converter::append_projection(config, state, request.messages))
        return std::move(*error);
    auto payload = Converter::projection_payload(config, request, state);
    if (auto* error = std::get_if<Failure>(&payload))
        return std::move(*error);
    if (auto error = finalize(state, std::get<ir::Json>(payload)))
        return std::move(*error);
    return payload;
}
template <class Converter>
ShapeResult<ir::Json> compose_projection(EndpointConfig const& config, ir::Request const& request,
                                         bool omit_updates = false) {
    return compose_projection_with<Converter>(config, request, omit_updates,
                                              [](auto&, auto&) -> ShapeStatus { return {}; });
}
enum class ProjectionUse { inspect, encode };
// Derive the wire-only L/R division from an owner-published round boundary.
// The history request, active-region labels (including marker eligibility),
// model policy, and tool dependencies are unchanged. Fail closed to the old
// layout when this capture cannot prove the exact end of the sealed round.
inline std::optional<ir::Request> sealed_round_wire_layout(ir::Request const& request,
                                                           std::string_view through) {
    if (through.empty() || request.left || !request.frozen_input || !request.active_input)
        return {};
    auto active = request.active_input.pin();
    std::size_t current = 0, sealed = 0;
    for (auto slice : active->slices())
        for (auto message : std::move(slice).messages()) {
            ++current;
            if (message.message_id == through) {
                if (sealed)
                    return {}; // ambiguous identity cannot authorize promotion
                sealed = current;
            }
        }
    if (!sealed)
        return {};
    auto combined = ir::NativeValues::compose_input(
        {{request.frozen_input, 0, request.frozen_input->count, {}}, {active, 0, sealed, {}}});
    auto* stable = std::get_if<ir::FrozenInput>(&combined);
    if (!stable)
        return {};
    ir::ActiveInput right;
    if (sealed < current) {
        auto split = ir::NativeValues::compose_input({{active, sealed, current - sealed, {}}});
        auto* tail = std::get_if<ir::FrozenInput>(&split);
        if (!tail)
            return {};
        auto selected = ir::NativeValues::as_active_input(std::move(*tail));
        auto* admitted = std::get_if<ir::ActiveInput>(&selected);
        if (!admitted)
            return {};
        right = std::move(*admitted);
    }
    auto result = request;
    result.frozen_input = std::move(*stable);
    result.active_input = std::move(right);
    return result;
}

template <class Converter> class ProjectionCache {
    using State = typename Converter::ProjectionState;
    struct DetachedKey {
        ir::FrozenInput::Identity receipt;
        std::vector<ir::MessageSlice::Identity> ranges;
        explicit DetachedKey(ir::FrozenInput const& input) : receipt(input.identity()) {
            ranges.reserve(input->slices().size());
            for (auto const& slice : input->slices())
                ranges.push_back(slice.identity());
        }
        bool matches(ir::FrozenInput const& input) const noexcept {
            return input && (receipt.matches(input) ||
                             std::ranges::equal(ranges, input->slices(),
                                                [](auto const& range, auto const& slice) {
                                                    return range.matches(slice);
                                                }));
        }
        bool prefix_of(ir::FrozenInput const& input) const noexcept {
            if (!input || ranges.size() > input->slices().size())
                return false;
            auto slices = input->slices();
            return std::ranges::equal(
                ranges, slices | std::views::take(ranges.size()),
                [](auto const& range, auto const& slice) { return range.matches(slice); });
        }
    };
    struct Entry {
        ir::FrozenLeftRef::Identity source;
        std::optional<DetachedKey> input;
        State state;
        decltype(projection_key<Converter>(std::declval<ir::Request const&>())) policy;
        bool omit_updates;
        ProjectionPurpose purpose;
    };
    static_assert(std::is_nothrow_move_constructible_v<Entry>);
    std::optional<Entry> cached_;
    struct ActiveEntry {
        DetachedKey key;
        State state;
    };
    static_assert(std::is_nothrow_move_constructible_v<ActiveEntry>);
    std::optional<ActiveEntry> active_;

    static bool can_inspect_state(State const& state, ProjectionPurpose purpose) noexcept {
        if constexpr (requires { Converter::can_inspect_projection(state, purpose); })
            return Converter::can_inspect_projection(state, purpose);
        else
            return false;
    }
    static void adapt_inspection(State& state, ProjectionPurpose purpose) noexcept {
        if constexpr (requires { Converter::adapt_projection_inspection(state, purpose); })
            Converter::adapt_projection_inspection(state, purpose);
    }

  public:
    // Cross-purpose borrowing is read-only and requires proof on the exact L
    // identity. An incompatible active prefix can be rebuilt without L.
    bool can_inspect_prefix(ir::Request const& request, bool omit_updates,
                            ProjectionPurpose purpose) const noexcept {
        return cached_ && cached_->policy == projection_key<Converter>(request) &&
               cached_->omit_updates == omit_updates && cached_->purpose != purpose &&
               cached_->source.matches(request.left) &&
               (cached_->input ? cached_->input->matches(request.frozen_input)
                               : !request.frozen_input) &&
               can_inspect_state(cached_->state, purpose);
    }
    template <class Output, class Validate, class Finish>
    ShapeResult<Output> project(EndpointConfig const& config, ir::Request const& request,
                                WireStorage& storage, Validate validate, bool omit_updates,
                                ProjectionUse use, Finish finish,
                                ProjectionPurpose purpose = ProjectionPurpose::ordinary,
                                [[maybe_unused]] bool permit_contiguous = false) {
        if (!request.has_prefix())
            return invalid_shape_request("missing frozen projection source");
        std::optional<Entry> replacement;
        auto key = projection_key<Converter>(request);
        bool contiguous = false, preserve_resident = false;
        if constexpr (requires { Converter::contiguous_main_prefix(request); }) {
            contiguous = permit_contiguous && use == ProjectionUse::encode &&
                         purpose == ProjectionPurpose::ordinary &&
                         Converter::contiguous_main_prefix(request);
            preserve_resident =
                !contiguous && cached_ && Converter::owns_contiguous_prefix(cached_->state);
        }
        bool borrowing =
            use == ProjectionUse::inspect && can_inspect_prefix(request, omit_updates, purpose);
        const bool same_policy = cached_ && cached_->policy == key &&
                                 cached_->omit_updates == omit_updates &&
                                 cached_->purpose == purpose;
        // A growing committed detached prefix must prove each previously
        // selected batch/range and metadata rule, not just the same scope.
        const bool detached_append =
            contiguous && same_policy && !request.left && cached_->source.matches(request.left) &&
            !borrowing && cached_->input && request.frozen_input &&
            cached_->input->ranges.size() < request.frozen_input->slices().size() &&
            cached_->input->prefix_of(request.frozen_input);
        [[maybe_unused]] const bool exchange =
            permit_contiguous && use == ProjectionUse::encode &&
            purpose == ProjectionPurpose::ordinary && !omit_updates && !request.left &&
            request.frozen_input && request.logical_scope_id == "pal:resident";
        [[maybe_unused]] std::size_t adopted = 0;
        bool reusable =
            borrowing ||
            (same_policy && (cached_->input ? cached_->input->matches(request.frozen_input)
                                            : !request.frozen_input));
        if (!reusable || !cached_->source.matches(request.left)) {
            std::vector<ir::FrozenLeftRef> additions;
            auto cursor = request.left;
            while (cursor && (!reusable || !cached_->source.matches(cursor))) {
                additions.push_back(cursor);
                cursor = cursor->read([](ir::FrozenLeftData const& data) { return data.parent; });
            }
            std::optional<State> incoming;
            auto skip = detached_append ? cached_->input->ranges.size() : 0;
            if constexpr (requires {
                              Converter::adopt_input(config, request, incoming, storage, skip);
                          }) {
                if (exchange)
                    adopted = Converter::adopt_input(config, request, incoming, storage, skip);
                // Source approval never grants target replay or feature permission.
                if (adopted) {
                    for (auto slice : request.frozen_input->slices() | std::views::take(adopted))
                        if (auto error = validate(slice.messages()))
                            return std::move(*error);
                    skip = adopted;
                }
            }
            State candidate = incoming ? std::move(*incoming)
                              : (cursor && reusable) || detached_append
                                  ? cached_->state
                                  : projection_state<Converter>(request, omit_updates, purpose);
            for (auto it = additions.rbegin(); it != additions.rend(); ++it) {
                // Take only the immutable owning batch pin under the read lease.
                // Parsing and storage sealing do not extend that borrow.
                auto batch =
                    (*it)->read([](ir::FrozenLeftData const& data) { return data.segment; });
                if (auto error = validate(batch))
                    return std::move(*error);
                if (auto error = Converter::append_projection(config, candidate, batch))
                    return std::move(*error);
                if (auto error = freeze_projection<Converter>(candidate, storage,
                                                              contiguous && !request.frozen_input))
                    return std::move(*error);
            }
            if (request.frozen_input) {
                for (auto const& slice : request.frozen_input->slices() | std::views::drop(skip)) {
                    if (auto error = validate(slice.messages()))
                        return std::move(*error);
                    if (auto error =
                            Converter::append_projection(config, candidate, slice.messages()))
                        return std::move(*error);
                }
                if (auto error = freeze_projection<Converter>(candidate, storage, contiguous))
                    return std::move(*error);
            }
            std::optional<DetachedKey> detached;
            if (use == ProjectionUse::encode && request.frozen_input)
                detached.emplace(request.frozen_input);
            replacement.emplace(Entry{request.left.identity(), std::move(detached),
                                      std::move(candidate), key, omit_updates, purpose});
        }
        // Cached L/detached leading state and active state have separate
        // ownership. Appending R must not invalidate the frozen L chunks.
        auto const& base = replacement ? replacement->state : cached_->state;
        std::optional<ActiveEntry> active_replacement;
        State const* prefix = std::addressof(base);
        if (request.active_input) {
            auto input = request.active_input.pin();
            bool compatible_active = !replacement && !preserve_resident && active_ &&
                                     (!borrowing || can_inspect_state(active_->state, purpose));
            bool active_hit = compatible_active && active_->key.matches(input);
            if (active_hit)
                prefix = std::addressof(active_->state);
            else {
                bool extending = compatible_active && active_->key.prefix_of(input);
                State candidate = extending ? active_->state : base;
                if (borrowing)
                    adapt_inspection(candidate, purpose);
                std::size_t skip = extending ? active_->key.ranges.size() : 0;
                for (auto const& slice : input->slices() | std::views::drop(skip)) {
                    if (auto error = validate(slice.messages()))
                        return std::move(*error);
                    if (auto error =
                            Converter::append_projection(config, candidate, slice.messages()))
                        return std::move(*error);
                }
                if (auto error = freeze_projection<Converter>(candidate, storage, false))
                    return std::move(*error);
                active_replacement.emplace(ActiveEntry{DetachedKey(input), std::move(candidate)});
                prefix = std::addressof(active_replacement->state);
            }
        }
        // Inspect uses disposable candidates. A failed or inspection-only
        // successor does not displace the exact previous encoded prefix.
        State current = use == ProjectionUse::inspect && active_replacement
                            ? std::move(active_replacement->state)
                        : use == ProjectionUse::inspect && replacement && !request.active_input
                            ? std::move(replacement->state)
                            : *prefix;
        if (borrowing)
            adapt_inspection(current, purpose);
        if (auto error = Converter::append_projection(config, current, request.messages))
            return std::move(*error);
        auto payload = Converter::projection_payload(config, request, current);
        if (auto* error = std::get_if<Failure>(&payload))
            return std::move(*error);
        auto result = finish(current, std::get<0>(payload));
        if (use == ProjectionUse::encode && !preserve_resident &&
            std::holds_alternative<Output>(result)) {
            if (replacement) {
                if constexpr (requires {
                                  Converter::publish_input(config, request, replacement->state,
                                                           storage, adopted);
                              })
                    if (exchange)
                        Converter::publish_input(config, request, replacement->state, storage,
                                                 adopted);
                cached_.emplace(std::move(*replacement));
                active_.reset();
            } else if (cached_->input && !cached_->input->receipt.matches(request.frozen_input))
                cached_->input->receipt = request.frozen_input.identity();
            if (active_replacement)
                active_.emplace(std::move(*active_replacement));
            else if (!request.active_input)
                active_.reset();
            else if (active_)
                active_->key.receipt = request.active_input.pin().identity();
        }
        return result;
    }
    template <class Validate, class Prepare>
    ShapeResult<http::Request>
    encode_with(EndpointConfig const& config, ir::Request const& request, WireStorage& storage,
                Validate validate, Prepare prepare, bool omit_updates = false,
                ProjectionPurpose purpose = ProjectionPurpose::ordinary,
                ProjectionUse use = ProjectionUse::encode, bool permit_contiguous = false) {
        return project<http::Request>(
            config, request, storage, std::move(validate), omit_updates, use,
            [&](State& current, ir::Json& root) -> ShapeResult<http::Request> {
                auto prepared = [&] {
                    if constexpr (requires { prepare(config, current, root); })
                        return prepare(config, current, root);
                    else
                        return prepare(config, root);
                }();
                if (auto* error = std::get_if<Failure>(&prepared))
                    return std::move(*error);
                auto lower = std::move(std::get<0>(prepared));
                auto splices = Converter::projection_splices(std::move(current));
                auto manifest = assemble_wire(root, splices, storage);
                if (auto* error = std::get_if<Failure>(&manifest))
                    return std::move(*error);
                lower.chunk_body = std::move(std::get<0>(manifest));
                return lower;
            },
            purpose, permit_contiguous);
    }
    template <class Validate>
    ShapeResult<http::Request> encode(EndpointConfig const& config, ir::Request const& request,
                                      bool streaming, WireStorage& storage, Validate validate,
                                      GenerationEvidence* evidence = nullptr,
                                      bool permit_contiguous = false) {
        return encode_with(
            config, request, storage, std::move(validate),
            [streaming, &request, evidence,
             &storage](EndpointConfig const& c, State& current,
                       ir::Json& root) -> ShapeResult<http::Request> {
                if constexpr (requires {
                                  Converter::finalize_projection_generation(
                                      c, request, current, root, evidence, storage);
                              }) {
                    if (auto error = Converter::finalize_projection_generation(
                            c, request, current, root, evidence, storage))
                        return std::move(*error);
                } else if constexpr (requires {
                                         Converter::finalize_projection_generation(
                                             c, request, current, root, evidence);
                                     }) {
                    if (auto error = Converter::finalize_projection_generation(c, request, current,
                                                                               root, evidence))
                        return std::move(*error);
                } else if constexpr (requires {
                                         Converter::finalize_projection_generation(c, request,
                                                                                   current, root);
                                     }) {
                    if (auto error =
                            Converter::finalize_projection_generation(c, request, current, root))
                        return std::move(*error);
                } else if constexpr (requires {
                                         Converter::finalize_generation(c, request, root);
                                     }) {
                    if (auto error = Converter::finalize_generation(c, request, root))
                        return std::move(*error);
                }
                return Converter::prepare_http(c, root, streaming);
            },
            false, ProjectionPurpose::ordinary, ProjectionUse::encode, permit_contiguous);
    }
};
}
