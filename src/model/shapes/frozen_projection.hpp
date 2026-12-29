#pragma once
#include "pal_native/drain.hpp"
#include "../../include/pal_native/json_write.hpp"
#include <utility>
#include "../../include/pal_native/transfer.hpp"
#include "pal_native/model_types.hpp"
#include "pal_native/utf8_whitespace.hpp"
#include "shape_validation.hpp"
#include "wire_json.hpp"
#include "../closed_input.hpp"
#include "../left_segments.hpp"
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
inline ShapeResult<http::UploadChunk> require_seal(http::UploadChunk sealed) {
    if (!sealed)
        return failure(FailureKind::unavailable, Extent::not_submitted,
                       "wire storage refused to seal chunk");
    return sealed;
}
inline ShapeResult<http::UploadChunk> seal_bytes(WireStorage* storage, std::string bytes) {
    return require_seal(storage->seal(transfer::move(bytes)));
}

// The existing UploadChunks are the pin inventory. Only the last packed
// block can grow; earlier entries are never copied, moved or re-addressed.
inline constexpr std::size_t wire_prefix_block_limit = 4 * 1024 * 1024;
// Forks pin one append cursor on the model lane. A fork may append only
// if its published prefix still ends at that cursor. Readers retain the
// backing bytes through UploadChunk and never see the mutable cursor.
class WireTail {
    flux_foundry::lite_ptr<std::unique_ptr<http::UploadArena> const> pin_;

  public:
    explicit operator bool() const noexcept {
        return pin_ && bool(*pin_);
    }
    std::size_t capacity() const noexcept {
        return (*pin_)->capacity();
    }
    std::size_t used() const noexcept {
        return (*pin_)->used();
    }
    bool extends(http::UploadChunk prefix) const noexcept {
        return (*pin_)->extends(transfer::move(prefix));
    }
    bool reserve(WireStorage* storage, std::size_t capacity) {
        auto arena = storage->reserve_upload(capacity);
        if (!arena)
            return false;
        auto next = flux_foundry::make_lite_ptr<std::unique_ptr<http::UploadArena> const>(
            transfer::move(arena));
        if (!next)
            return false;
        pin_.swap(next);
        return true;
    }
    http::UploadChunk append(std::span<http::UploadChunk const> parts,
                             http::UploadChunk const* prefix) {
        return (*pin_)->append(parts, prefix);
    }
};
struct CappedWireLane {
    std::optional<WireTail> tail;
    std::size_t packed = 0;
    explicit operator bool() const noexcept {
        return bool(tail);
    }
};
struct PackedWireSuffix {
    std::size_t first;
    WireTail tail;
    std::vector<http::UploadChunk> blocks;
    bool append_block(std::span<http::UploadChunk const> parts, http::UploadChunk const* prefix) {
        if (parts.empty() && !prefix)
            return false;
        auto packed = parts.empty() ? *prefix : tail.append(parts, prefix);
        if (!packed)
            return false;
        blocks.push_back(transfer::move(packed));
        return true;
    }
};

inline ShapeResult<std::optional<PackedWireSuffix>>
pack_frozen_run(WireStorage* storage, CappedWireLane const* lane,
                std::span<http::UploadChunk const> parts, std::size_t ceiling) {
    if (ceiling < 4 || lane->packed > parts.size())
        return invalid_shape_request("invalid capped wire prefix extent");
    if (lane->packed == parts.size())
        return std::optional<PackedWireSuffix>{};
    constexpr std::size_t initial = 256 * 1024;
    const auto start = lane->packed;
    const bool extend = start && lane->tail && lane->tail->used() < ceiling &&
                        lane->tail->extends(parts[start - 1]);
    const auto first = extend ? start - 1 : start;
    std::size_t total = 0;
    for (auto i = first; i < parts.size(); ++i) {
        auto const* part = &parts[i];
        if (!*part || part->bytes().size() > std::numeric_limits<std::size_t>::max() - total)
            return invalid_shape_request("capped wire prefix extent");
        total += part->bytes().size();
    }
    if (!total)
        return std::optional<PackedWireSuffix>{};
    PackedWireSuffix result{first, lane->tail.value_or(WireTail{}), {}};
    std::size_t at = first, offset = 0, remaining = total;
    http::UploadChunk const* prefix = nullptr;
    if (extend && (total <= result.tail.capacity() || result.tail.capacity() >= ceiling)) {
        prefix = &parts[at++];
        remaining -= prefix->bytes().size();
    } else {
        const auto previous = result.tail ? std::min(ceiling, result.tail.capacity()) : 0;
        const auto geometric = previous ? previous + std::min(previous, ceiling - previous)
                                        : std::min(initial, ceiling);
        if (!result.tail.reserve(storage, std::min(ceiling, std::max(geometric, remaining))))
            return std::optional<PackedWireSuffix>{};
    }
    std::vector<http::UploadChunk> pieces;
    while (remaining) {
        const auto available = result.tail.capacity() - result.tail.used();
        auto room = available;
        pieces.clear();
        while (room && at < parts.size()) {
            auto const* source = &parts[at];
            auto bytes = source->bytes();
            if (offset == bytes.size()) {
                ++at;
                offset = 0;
                continue;
            }
            auto n = std::min(room, bytes.size() - offset);
            if (source->utf8_proved() && n < bytes.size() - offset) {
                // Each packed block remains independently valid UTF-8.
                while (n && (static_cast<unsigned char>(bytes[offset + n]) & 0xc0) == 0x80)
                    --n;
                if (!n)
                    break;
            }
            auto slice = source->slice(offset, n);
            if (!slice)
                return invalid_shape_request("capped wire slice refused");
            pieces.push_back(*transfer::move(slice));
            room -= n;
            remaining -= n;
            offset += n;
            if (offset == bytes.size()) {
                ++at;
                offset = 0;
            }
        }
        if (!result.append_block(pieces, prefix))
            return invalid_shape_request("capped wire append refused");
        prefix = nullptr;
        // A full block (or insufficient room for the next code point) retires
        // this append cursor. Only the last cursor is published.
        if (remaining && !result.tail.reserve(storage, ceiling))
            return std::optional<PackedWireSuffix>{};
    }
    if (result.blocks.empty())
        return std::optional<PackedWireSuffix>{};
    return std::optional<PackedWireSuffix>(transfer::move(result));
}

inline void commit_wire_suffix(CappedWireLane* lane, std::vector<http::UploadChunk>* chunks,
                               std::size_t end, PackedWireSuffix packed) {
    auto where = chunks->erase(chunks->begin() + static_cast<std::ptrdiff_t>(packed.first),
                               chunks->begin() + static_cast<std::ptrdiff_t>(end));
    chunks->insert(where, std::make_move_iterator(packed.blocks.begin()),
                   std::make_move_iterator(packed.blocks.end()));
    lane->packed = packed.first + packed.blocks.size();
    lane->tail.emplace(transfer::move(packed).tail);
}

inline ShapeStatus pack_closed_wire_lane(WireStorage* storage, CappedWireLane* lane,
                                         std::vector<http::UploadChunk>* chunks, bool pack_single) {
    // Preserve the shapes that deliberately preallocate even a one-piece lane.
    if (chunks->empty() || (!pack_single && !*lane && chunks->size() == 1 &&
                            chunks->front().bytes().size() <= wire_prefix_block_limit))
        return {};
    auto result = pack_frozen_run(storage, lane, *chunks, wire_prefix_block_limit);
    if (std::holds_alternative<Failure>(result))
        return std::get<Failure>(transfer::move(result));
    if (auto packed = std::get<std::optional<PackedWireSuffix>>(transfer::move(result)))
        commit_wire_suffix(lane, chunks, chunks->size(), *transfer::move(packed));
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
    std::optional<lease::access::exclusive_access<WireStorage>> storage_;
    std::string pending_;
    std::vector<http::UploadChunk> chunks_;
    ShapeStatus failed_;
    void reject(Failure value) {
        if (!failed_)
            failed_.emplace(transfer::move(value));
    }
    void key(std::string_view name) {
        auto key = ir::Json(std::string(name));
        json(&key);
        text(":");
    }

  public:
    explicit WireWriter(lease::access::exclusive_access<WireStorage> storage)
        : storage_(transfer::move(storage)) {}
    void text(std::string_view value) {
        if (!failed_)
            pending_.append(value);
    }
    void json(ir::Json const* value) {
        if (failed_)
            return;
        auto encoded = dump_wire(value);
        if (std::holds_alternative<Failure>(encoded))
            reject(std::get<Failure>(transfer::move(encoded)));
        else
            pending_ += std::get<0>(encoded);
    }
    void flush() {
        if (failed_ || pending_.empty())
            return;
        auto sealed = require_seal((*storage_)->seal(std::exchange(pending_, {})));
        if (std::holds_alternative<Failure>(sealed))
            reject(std::get<Failure>(transfer::move(sealed)));
        else
            chunks_.push_back(std::get<0>(transfer::move(sealed)));
        pending_.clear();
    }
    void existing(std::vector<http::UploadChunk> const* refs) {
        if (failed_ || refs->empty())
            return;
        flush();
        if (!failed_)
            chunks_.insert(chunks_.end(), refs->begin(), refs->end());
    }
    void existing(http::UploadChunk const* ref) {
        if (failed_)
            return;
        flush();
        if (!failed_)
            chunks_.push_back(*ref);
    }
    void string_value(ir::Json const* tail, std::vector<http::UploadChunk> const* prefix,
                      http::UploadChunk const* trailing) {
        if (failed_)
            return;
        if (!tail->is_string()) {
            reject(invalid_shape_request("wire string splice type"));
            return;
        }
        auto encoded = dump_wire(tail);
        if (std::holds_alternative<Failure>(encoded)) {
            reject(std::get<Failure>(transfer::move(encoded)));
            return;
        }
        auto suffix = std::get<0>(transfer::move(encoded));
        text("\"");
        existing(prefix);
        if (!failed_)
            pending_.append(suffix, 1, suffix.size() - 2);
        if (trailing)
            existing(trailing);
        text("\"");
    }
    // A seam is a synchronous borrow of a request-owned pin inventory only.
    void item(ir::Json const* value, ItemSeam const* seam) {
        if (failed_)
            return;
        if (!seam || (seam->frozen.empty() && !seam->trailing)) {
            json(value);
            return;
        }
        if (!value->is_object() || !value->contains("content")) {
            reject(invalid_shape_request("missing wire seam field"));
            return;
        }
        text("{");
        bool first = true;
        for (auto it = value->begin(); it != value->end() && !failed_; ++it) {
            if (!first)
                text(",");
            first = false;
            key(it.key());
            if (it.key() != "content")
                json(&*it);
            else if (seam->kind == SpliceKind::array)
                array_value(&*it, &seam->frozen, nullptr, nullptr, nullptr);
            else
                string_value(&*it, &seam->frozen, seam->trailing ? &*seam->trailing : nullptr);
        }
        text("}");
    }
    bool array_items(ir::Json const* tail, std::vector<http::UploadChunk> const* prefix,
                     ItemSeam const* seam, bool preceding) {
        if (failed_)
            return preceding;
        if (!tail->is_array()) {
            reject(invalid_shape_request("wire array splice type"));
            return preceding;
        }
        if (seam && tail->empty()) {
            reject(invalid_shape_request("missing wire seam item"));
            return preceding;
        }
        if (!prefix->empty()) {
            if (preceding)
                text(",");
            existing(prefix);
            preceding = true;
        }
        for (std::size_t i = 0; i < tail->size() && !failed_; ++i) {
            if (preceding)
                text(",");
            item(&(*tail)[i], i == 0 ? seam : nullptr);
            preceding = true;
        }
        return preceding;
    }
    void array_value(ir::Json const* tail, std::vector<http::UploadChunk> const* prefix,
                     ItemSeam const* seam, WireHead const* head, RootWireEdits* edit) {
        text("[");
        bool preceding =
            head && array_items(&head->tail, &head->prefix,
                                head->first_item ? &*head->first_item : nullptr, false);
        preceding = array_items(tail, prefix, seam, preceding);
        if (edit) {
            flush();
            edit->array_end_chunk.emplace(chunks_.size());
            edit->array_nonempty = preceding;
        }
        text("]");
    }
    void root(ir::Json const* value, std::span<WireSplice const> splices, RootWireEdits* edit) {
        if (!value->is_object()) {
            reject(invalid_shape_request("wire root must be object"));
            return;
        }
        for (auto splice = splices.begin(); splice != splices.end(); ++splice)
            if ((!splice->prefix.empty() || splice->first_item || splice->head) &&
                !value->contains(splice->field)) {
                reject(invalid_shape_request("missing frozen wire field"));
                return;
            }
        text("{");
        bool first = true;
        for (auto it = value->begin(); it != value->end() && !failed_; ++it) {
            bool omit = edit && it.key() == edit->omit_field;
            if (omit) {
                if (first) {
                    reject(invalid_shape_request("wire edit cannot omit first root field"));
                    return;
                }
                flush();
                edit->omitted_chunk.emplace(chunks_.size());
            }
            if (!first)
                text(",");
            first = false;
            key(it.key());
            auto found = splices.begin();
            while (found != splices.end() && found->field != it.key())
                ++found;
            if (edit && it.key() == edit->number_field) {
                if (!it->is_number_integer() || found != splices.end()) {
                    reject(invalid_shape_request("wire numeric edit field"));
                    return;
                }
                flush();
                edit->number_chunk.emplace(chunks_.size());
                json(&*it);
                flush();
            } else if (edit && !edit->replace_field.empty() && it.key() == edit->replace_field) {
                if (found != splices.end()) {
                    reject(invalid_shape_request("wire replacement cannot edit a spliced field"));
                    return;
                }
                flush();
                edit->replaced_chunk.emplace(chunks_.size());
                json(&*it);
                flush();
            } else if (edit && it.key() == edit->array_field) {
                if (found == splices.end()) {
                    std::vector<http::UploadChunk> empty;
                    array_value(&*it, &empty, nullptr, nullptr, edit);
                } else if (found->kind == SpliceKind::array)
                    array_value(&*it, &found->prefix,
                                found->first_item ? &*found->first_item : nullptr,
                                found->head ? &*found->head : nullptr, edit);
                else {
                    reject(invalid_shape_request("wire array edit field"));
                    return;
                }
            } else if (found == splices.end() ||
                       (found->prefix.empty() && !found->first_item && !found->head))
                json(&*it);
            else if (found->kind == SpliceKind::array)
                array_value(&*it, &found->prefix, found->first_item ? &*found->first_item : nullptr,
                            found->head ? &*found->head : nullptr, nullptr);
            else
                string_value(&*it, &found->prefix, nullptr);
            if (omit)
                flush();
        }
        text("}");
    }
    ShapeResult<std::vector<http::UploadChunk>> finish() && {
        flush();
        // The consumed writer must return its authority before the caller
        // edits the assembled request or seals its keepalive companion.
        storage_.reset();
        if (failed_)
            return *std::exchange(failed_, std::nullopt);
        return std::exchange(chunks_, {});
    }
};

inline ShapeStatus freeze_array_values(std::vector<http::UploadChunk>* out,
                                       std::size_t* frozen_count, ir::Json const* values,
                                       std::size_t count, WireStorage* storage) {
    if (!count)
        return {};
    if (!values->is_array() || count > values->size() ||
        count > std::numeric_limits<std::size_t>::max() - *frozen_count)
        return invalid_shape_request("wire item count overflow");
    bool observer = storage && storage->observes_runs();
    std::vector<std::size_t> ends;
    if (observer)
        ends.reserve(count);
    std::string bytes;
    for (std::size_t i = 0; i < count; ++i) {
        if (*frozen_count || i)
            bytes.push_back(',');
        auto encoded = dump_wire(&(*values)[i]);
        if (std::holds_alternative<Failure>(encoded))
            return std::get<Failure>(transfer::move(encoded));
        bytes += std::get<0>(encoded);
        if (observer)
            ends.push_back(bytes.size());
    }
    auto sealed = seal_bytes(storage, transfer::move(bytes));
    if (std::holds_alternative<Failure>(sealed))
        return std::get<Failure>(transfer::move(sealed));
    out->push_back(std::get<0>(transfer::move(sealed)));
    if (observer)
        storage->closed_run(out->back(), transfer::move(ends));
    *frozen_count += count;
    return {};
}
// Python's string merge uses Unicode whitespace. Only trim a validated
// scalar at the boundary; malformed bytes are retained for the ordinary
// typed wire validator. Neither operation scans the interior of the text.
inline bool seam_whitespace(std::string_view scalar) noexcept {
    if (!ir::valid_utf8(scalar))
        return false;
    std::size_t pos = 0;
    return !scalar.empty() && utf8::consume_whitespace(scalar, &pos) && pos == scalar.size();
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
inline ShapeResult<http::UploadChunk> seal_string_content(WireStorage* storage,
                                                          std::string_view text) {
    auto token = ir::Json(std::string(text));
    if (auto error = validate_wire_json(&token))
        return request_ir_failure(error->kind, std::string(error->diagnostic));
    auto value = token.dump();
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
    ShapeStatus freeze(WireStorage* storage, bool keep_last, bool string_seam) {
        if (!tail.is_array())
            return invalid_shape_request("wire array tail type");
        auto count = tail.size() - (keep_last && !tail.empty() ? 1 : 0);
        if (count) {
            if (count > std::numeric_limits<std::size_t>::max() - frozen_items)
                return invalid_shape_request("wire item count overflow");
            if (!seam) {
                if (auto error = freeze_array_values(&frozen, &frozen_items, &tail, count, storage))
                    return error;
            } else {
                WireWriter writer(lease::access::make_rw(*storage));
                for (std::size_t i = 0; i < count; ++i) {
                    if (frozen_items || i)
                        writer.text(",");
                    writer.item(&tail[i], i == 0 ? &*seam : nullptr);
                }
                auto pieces = transfer::move(writer).finish();
                if (std::holds_alternative<Failure>(pieces))
                    return std::get<Failure>(transfer::move(pieces));
                auto refs = std::get<0>(transfer::move(pieces));
                frozen.reserve(frozen.size() + refs.size());
                for (auto ref : transfer::Drain{transfer::move(refs)})
                    frozen.push_back(transfer::move(ref));
                frozen_items += count;
            }
            seam.reset();
        }
        if (!keep_last || tail.empty()) {
            wire_json::replace(&tail, ir::Json::array());
            seam.reset();
            return {};
        }
        auto last = std::exchange(tail.back(), {});
        wire_json::replace(&tail, ir::Json::array());
        if (last.contains("content") && last.at("content").is_array()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::array, {}, 0, false, {}});
            if (seam->kind != SpliceKind::array)
                return invalid_shape_request("wire seam changed kind");
            auto* content = &last.at("content");
            if (auto error = freeze_array_values(&seam->frozen, &seam->blocks, content,
                                                 content->size(), storage))
                return error;
            wire_json::replace(content, ir::Json::array());
        } else if (string_seam && last.contains("content") && last.at("content").is_string()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::string, {}, 0, false, {}});
            if (seam->kind != SpliceKind::string)
                return invalid_shape_request("wire seam changed kind");
            auto* content = &last.at("content").get_ref<std::string&>();
            if (!content->empty()) {
                if (seam->trailing)
                    return invalid_shape_request("untrimmed system seam changed");
                auto end = seam_trim_end(*content);
                auto length = end ? end : (seam->nonblank ? 0 : content->size());
                if (length) {
                    auto sealed =
                        seal_string_content(storage, std::string_view(*content).substr(0, length));
                    if (std::holds_alternative<Failure>(sealed))
                        return std::get<Failure>(transfer::move(sealed));
                    seam->frozen.push_back(std::get<0>(transfer::move(sealed)));
                }
                if (length < content->size()) {
                    auto sealed =
                        seal_string_content(storage, std::string_view(*content).substr(length));
                    if (std::holds_alternative<Failure>(sealed))
                        return std::get<Failure>(transfer::move(sealed));
                    seam->trailing.emplace(std::get<0>(transfer::move(sealed)));
                }
                if (end)
                    seam->nonblank = true;
                content->clear();
            }
        } else
            seam.reset();
        tail.push_back(transfer::move(last));
        return {};
    }
    // Detach only the sealed prefix. The tail belongs to the final JSON row.
    WireSplice take_splice(std::string_view field) noexcept {
        frozen_items = 0;
        return {field, SpliceKind::array, std::exchange(frozen, {}), std::exchange(seam, {}), {}};
    }
    WireHead take_head() noexcept {
        frozen_items = 0;
        return {std::exchange(tail, {}), std::exchange(frozen, {}), std::exchange(seam, {})};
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
    ShapeStatus freeze(WireStorage* storage) {
        if (tail.empty())
            return {};
        auto sealed = seal_string_content(storage, tail);
        if (std::holds_alternative<Failure>(sealed))
            return std::get<Failure>(transfer::move(sealed));
        frozen.push_back(std::get<0>(transfer::move(sealed)));
        tail.clear();
        return {};
    }
    WireSplice take_splice(std::string_view field) noexcept {
        return {field, SpliceKind::string, std::exchange(frozen, {}), {}, {}};
    }
};
inline ShapeResult<http::ChunkBody>
assemble_wire(ir::Json const* root, std::span<WireSplice const> splices, WireStorage* storage) {
    WireWriter writer(lease::access::make_rw(*storage));
    writer.root(root, splices, nullptr);
    auto chunks = transfer::move(writer).finish();
    if (std::holds_alternative<Failure>(chunks))
        return std::get<Failure>(transfer::move(chunks));
    return http::ChunkBody{std::get<0>(transfer::move(chunks))};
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
auto projection_state(ir::Request const* request, bool omit_updates, ProjectionPurpose purpose) {
    if constexpr (requires { Converter::projection_state(request, omit_updates, purpose); })
        return Converter::projection_state(request, omit_updates, purpose);
    else if constexpr (requires { Converter::projection_state(request, omit_updates); })
        return Converter::projection_state(request, omit_updates);
    else
        return typename Converter::ProjectionState{};
}
template <class Converter> auto projection_key(ir::Request const* request) {
    if constexpr (requires { Converter::projection_key(request); })
        return Converter::projection_key(request);
    else
        return std::monostate{};
}
template <class Converter, class State>
ShapeStatus freeze_projection(State* state, WireStorage* storage, bool committed_left) {
    if constexpr (requires { Converter::freeze_projection(state, storage, committed_left); })
        return Converter::freeze_projection(state, storage, committed_left);
    else
        return Converter::freeze_projection(state, storage);
}
// Own the candidate until the complete payload has been validated. A
// failed projection never mutates a published cache entry. Only encoding
// consumes the state to extract its sealed splices.
// A projection completes synchronously and hands its owned inputs to the
// finalizer exactly once. The callable itself remains immutable.
template <class Inputs, class Finish> struct ProjectionFinish {
    std::optional<Inputs> inputs;
    Finish finish;
    ProjectionFinish(Inputs initial, Finish operation)
        : inputs(transfer::move(initial)), finish(transfer::move(operation)) {}
    auto operator()(auto draft) {
        return finish(*std::exchange(inputs, std::nullopt), transfer::move(draft));
    }
};
template <class Converter> struct ProjectionDraft {
    using State = typename Converter::ProjectionState;
    State state;
    ir::Json root{};
    ShapeStatus append(EndpointConfig const* config, ir::MessageRange messages) {
        return Converter::append_projection(config, &state, transfer::move(messages));
    }
    ShapeStatus freeze(WireStorage* storage, bool contiguous) {
        return freeze_projection<Converter>(&state, storage, contiguous);
    }
    ShapeStatus populate(EndpointConfig const* config, ir::Request const* request) {
        if (auto error = append(config, ir::MessageRange(request->messages)))
            return error;
        auto value = Converter::projection_payload(config, request, &state);
        if (std::holds_alternative<Failure>(value))
            return std::get<Failure>(transfer::move(value));
        wire_json::replace(&root, std::get<0>(transfer::move(value)));
        return {};
    }
    template <class Finalize> ShapeResult<ir::Json> finish(Finalize finalize) {
        if (auto error = finalize(&state, &root))
            return *transfer::move(error);
        return std::exchange(root, {});
    }
    template <class Render, class... Args> auto render(Render fn, Args... args) {
        return fn(&state, &root, transfer::move(args)...);
    }
    template <class Prepare> auto prepare_http(EndpointConfig const* config, Prepare prepare) {
        if constexpr (requires { prepare(config, &state, &root); })
            return prepare(config, &state, &root);
        else
            return prepare(config, &root);
    }
    auto describe(ir::Request const* request) const {
        return Converter::describe_projection(request, &state);
    }
};
// Encoding accumulates only the optional evidence this shape supports.
// Materialize the immutable public receipt at successful stream admission.
struct EvidenceDraft {
    std::optional<CacheMarkerEvidence> markers;
    std::optional<ir::WireDescriptionRef> wire_description;
    std::optional<anthropic_cache::Evidence> anthropic;
    GenerationEvidence finish() {
        return {std::exchange(markers, {}),
                std::exchange(wire_description, {}).value_or(ir::WireDescriptionRef{}),
                std::exchange(anthropic, {})};
    }
};
struct ProjectedBody {
    ir::Json root;
    template <class Prepare>
    auto prepare(EndpointConfig const* config, bool streaming, Prepare fn) {
        return fn(config, &root, streaming);
    }
    template <class Prepare> ShapeResult<http::Request> post(Prepare prepare) {
        auto lower = prepare(&root);
        if (std::holds_alternative<Failure>(lower))
            return std::get<Failure>(transfer::move(lower));
        auto bytes = encode();
        if (std::holds_alternative<Failure>(bytes))
            return std::get<Failure>(transfer::move(bytes));
        auto request = std::get<http::Request>(transfer::move(lower));
        request.body.emplace(std::get<0>(transfer::move(bytes)));
        return request;
    }
    ShapeResult<std::string> encode() const {
        return dump_wire(&root);
    }
    ShapeResult<http::ChunkBody> assemble(std::span<WireSplice const> parts,
                                          WireStorage* storage) const {
        return assemble_wire(&root, parts, storage);
    }
};
template <class Converter, class Finalize>
ShapeResult<ir::Json> compose_projection_with(EndpointConfig const* config,
                                              ir::Request const* request, bool omit_updates,
                                              Finalize finalize, ProjectionPurpose purpose) {
    ProjectionDraft<Converter> draft{projection_state<Converter>(request, omit_updates, purpose)};
    for (auto batch : transfer::Drain{left_segments(request->left)}) {
        if (auto error = validate_messages(config, ir::MessageRange(batch), Converter::features))
            return *transfer::move(error);
        if (auto error = draft.append(config, ir::MessageRange(batch)))
            return *transfer::move(error);
    }
    if (request->frozen_input)
        for (auto slice : request->frozen_input->slices()) {
            if (auto error = validate_messages(config, slice.messages(), Converter::features))
                return *transfer::move(error);
            if (auto error = draft.append(config, slice.messages()))
                return *transfer::move(error);
        }
    if (request->active_input)
        for (auto slice : request->active_input->slices()) {
            if (auto error = validate_messages(config, slice.messages(), Converter::features))
                return *transfer::move(error);
            if (auto error = draft.append(config, slice.messages()))
                return *transfer::move(error);
        }
    if (auto error = draft.populate(config, request))
        return *transfer::move(error);
    return draft.finish(transfer::move(finalize));
}
template <class Converter>
ShapeResult<ir::Json> compose_projection(EndpointConfig const* config, ir::Request const* request,
                                         bool omit_updates) {
    return compose_projection_with<Converter>(
        config, request, omit_updates, [](auto*, auto*) -> ShapeStatus { return {}; },
        ProjectionPurpose::ordinary);
}
enum class ProjectionUse { inspect, encode };
// Derive the wire-only L/R division from an owner-published round boundary.
// The history request, active-region labels (including marker eligibility),
// model policy, and tool dependencies are unchanged. Fail closed to the old
// layout when this capture cannot prove the exact end of the sealed round.
inline std::optional<ir::Request> sealed_round_wire_layout(ir::Request const* request,
                                                           std::string_view through) {
    if (through.empty() || request->left || !request->frozen_input || !request->active_input)
        return {};
    auto active = request->active_input.pin();
    std::size_t current = 0, sealed = 0;
    for (auto slice : active->slices())
        for (auto message : transfer::move(slice).messages()) {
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
        {{request->frozen_input, 0, request->frozen_input->count, {}}, {active, 0, sealed, {}}});
    auto* stable = std::get_if<ir::FrozenInput>(&combined);
    if (!stable)
        return {};
    std::optional<ir::ActiveInput> right;
    if (sealed < current) {
        auto split = ir::NativeValues::compose_input({{active, sealed, current - sealed, {}}});
        auto* tail = std::get_if<ir::FrozenInput>(&split);
        if (!tail)
            return {};
        auto selected =
            ir::NativeValues::as_active_input(std::get<ir::FrozenInput>(transfer::move(split)));
        auto* admitted = std::get_if<ir::ActiveInput>(&selected);
        if (!admitted)
            return {};
        right.emplace(std::get<ir::ActiveInput>(transfer::move(selected)));
    }
    return request->projected(request->messages, request->left,
                              std::get<ir::FrozenInput>(transfer::move(combined)),
                              transfer::move(right).value_or(ir::ActiveInput{}));
}

template <class Converter> class ProjectionCache {
    using State = typename Converter::ProjectionState;
    struct DetachedKey {
        std::optional<ir::FrozenInput::Identity> receipt;
        std::vector<ir::MessageSlice::Identity> ranges;
        explicit DetachedKey(ir::FrozenInput const* input) : receipt(input->identity()) {
            ranges.reserve((*input)->slices().size());
            for (auto slice : (*input)->slices())
                ranges.push_back(slice.identity());
        }
        bool matches(ir::FrozenInput const* input) const noexcept {
            return *input && ((receipt && receipt->matches(*input)) ||
                              (ranges.size() == (*input)->slices().size() && prefix_of(input)));
        }
        bool prefix_of(ir::FrozenInput const* input) const noexcept {
            if (!*input || ranges.size() > (*input)->slices().size())
                return false;
            auto slices = (*input)->slices();
            for (std::size_t i = 0; i < ranges.size(); ++i)
                if (!ranges[i].matches(slices[static_cast<std::ptrdiff_t>(i)]))
                    return false;
            return true;
        }
    };
    struct Entry {
        ir::FrozenLeftRef::Identity source;
        std::optional<DetachedKey> input;
        State state;
        decltype(projection_key<Converter>(&std::declval<ir::Request const&>())) policy;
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

    static bool can_inspect_state(State const* state, ProjectionPurpose purpose) noexcept {
        if constexpr (requires { Converter::can_inspect_projection(state, purpose); })
            return Converter::can_inspect_projection(state, purpose);
        else
            return false;
    }
    static void adapt_inspection(State* state, ProjectionPurpose purpose) noexcept {
        if constexpr (requires { Converter::adapt_projection_inspection(state, purpose); })
            Converter::adapt_projection_inspection(state, purpose);
    }

    // Only some shapes need cache evidence or wire storage to finish a request.
    static ShapeStatus finalize(EndpointConfig const* c, ir::Request const* request, State* current,
                                ir::Json* root, EvidenceDraft* evidence, WireStorage* storage) {
        if constexpr (requires {
                          Converter::finalize_projection_generation(c, request, current, root,
                                                                    evidence, storage);
                      })
            return Converter::finalize_projection_generation(c, request, current, root, evidence,
                                                             storage);
        else if constexpr (requires {
                               Converter::finalize_projection_generation(c, request, current, root,
                                                                         evidence);
                           })
            return Converter::finalize_projection_generation(c, request, current, root, evidence);
        else if constexpr (requires {
                               Converter::finalize_projection_generation(c, request, current, root);
                           })
            return Converter::finalize_projection_generation(c, request, current, root);
        else if constexpr (requires { Converter::finalize_generation(c, request, root); })
            return Converter::finalize_generation(c, request, root);
        else
            return {};
    }

  public:
    // Cross-purpose borrowing is read-only and requires proof on the exact L
    // identity. An incompatible active prefix can be rebuilt without L.
    bool can_inspect_prefix(ir::Request const* request, bool omit_updates,
                            ProjectionPurpose purpose) const noexcept {
        return cached_ && cached_->policy == projection_key<Converter>(request) &&
               cached_->omit_updates == omit_updates && cached_->purpose != purpose &&
               cached_->source.matches(request->left) &&
               (cached_->input ? cached_->input->matches(&request->frozen_input)
                               : !request->frozen_input) &&
               can_inspect_state(&cached_->state, purpose);
    }
    template <class Output, class Validate, class Finish>
    ShapeResult<Output> project(EndpointConfig const* config, ir::Request const* request,
                                WireStorage* storage, Validate validate, bool omit_updates,
                                ProjectionUse use, Finish finish, ProjectionPurpose purpose,
                                [[maybe_unused]] bool permit_contiguous) {
        if (!request->has_prefix())
            return invalid_shape_request("missing frozen projection source");
        std::optional<Entry> replacement;
        auto key = projection_key<Converter>(request);
        bool contiguous = false, preserve_resident = false;
        if constexpr (requires { Converter::contiguous_main_prefix(request); }) {
            contiguous = permit_contiguous && use == ProjectionUse::encode &&
                         purpose == ProjectionPurpose::ordinary &&
                         Converter::contiguous_main_prefix(request);
            preserve_resident =
                !contiguous && cached_ && Converter::owns_contiguous_prefix(&cached_->state);
        }
        bool borrowing =
            use == ProjectionUse::inspect && can_inspect_prefix(request, omit_updates, purpose);
        const bool same_policy = cached_ && cached_->policy == key &&
                                 cached_->omit_updates == omit_updates &&
                                 cached_->purpose == purpose;
        // A growing committed detached prefix must prove each previously
        // selected batch/range and metadata rule, not just the same scope.
        const bool detached_append =
            contiguous && same_policy && !request->left && cached_->source.matches(request->left) &&
            !borrowing && cached_->input && request->frozen_input &&
            cached_->input->ranges.size() < request->frozen_input->slices().size() &&
            cached_->input->prefix_of(&request->frozen_input);
        [[maybe_unused]] const bool exchange =
            permit_contiguous && use == ProjectionUse::encode &&
            purpose == ProjectionPurpose::ordinary && !omit_updates && !request->left &&
            request->frozen_input && request->logical_scope_id == "pal:resident";
        [[maybe_unused]] std::size_t adopted = 0;
        bool reusable =
            borrowing ||
            (same_policy && (cached_->input ? cached_->input->matches(&request->frozen_input)
                                            : !request->frozen_input));
        if (!reusable || !cached_->source.matches(request->left)) {
            auto additions = left_extension(request->left, reusable ? &cached_->source : nullptr);
            std::optional<State> incoming;
            auto skip = detached_append ? cached_->input->ranges.size() : 0;
            if constexpr (requires {
                              Converter::adopt_input(config, request, &incoming, storage, skip);
                          }) {
                if (exchange)
                    adopted = Converter::adopt_input(config, request, &incoming, storage, skip);
                // Source approval never grants target replay or feature permission.
                if (adopted) {
                    for (auto slice : request->frozen_input->slices() | std::views::take(adopted))
                        if (auto error = validate(slice.messages()))
                            return *transfer::move(error);
                    skip = adopted;
                }
            }
            ProjectionDraft<Converter> candidate{
                incoming ? *transfer::move(incoming)
                : additions.matched || detached_append
                    ? State(cached_->state)
                    : projection_state<Converter>(request, omit_updates, purpose)};
            for (auto batch : transfer::Drain{transfer::move(additions).segments}) {
                if (auto error = validate(ir::MessageRange(batch)))
                    return *transfer::move(error);
                if (auto error = candidate.append(config, ir::MessageRange(batch)))
                    return *transfer::move(error);
                if (auto error = candidate.freeze(storage, contiguous && !request->frozen_input))
                    return *transfer::move(error);
            }
            if (request->frozen_input) {
                for (auto slice : request->frozen_input->slices() | std::views::drop(skip)) {
                    if (auto error = validate(slice.messages()))
                        return *transfer::move(error);
                    if (auto error = candidate.append(config, slice.messages()))
                        return *transfer::move(error);
                }
                if (auto error = candidate.freeze(storage, contiguous))
                    return *transfer::move(error);
            }
            std::optional<DetachedKey> detached;
            if (use == ProjectionUse::encode && request->frozen_input)
                detached.emplace(&request->frozen_input);
            replacement.emplace(Entry{request->left.identity(), transfer::move(detached),
                                      transfer::move(candidate).state, key, omit_updates, purpose});
        }
        // Cached L/detached leading state and active state have separate
        // ownership. Appending R must not invalidate the frozen L chunks.
        auto const* base = replacement ? &replacement->state : &cached_->state;
        std::optional<ActiveEntry> active_replacement;
        State const* prefix = base;
        if (request->active_input) {
            auto input = request->active_input.pin();
            bool compatible_active = !replacement && !preserve_resident && active_ &&
                                     (!borrowing || can_inspect_state(&active_->state, purpose));
            bool active_hit = compatible_active && active_->key.matches(&input);
            if (active_hit)
                prefix = std::addressof(active_->state);
            else {
                bool extending = compatible_active && active_->key.prefix_of(&input);
                ProjectionDraft<Converter> candidate{extending ? active_->state : *base};
                if (borrowing)
                    adapt_inspection(&candidate.state, purpose);
                std::size_t skip = extending ? active_->key.ranges.size() : 0;
                for (auto slice : input->slices() | std::views::drop(skip)) {
                    if (auto error = validate(slice.messages()))
                        return *transfer::move(error);
                    if (auto error = candidate.append(config, slice.messages()))
                        return *transfer::move(error);
                }
                if (auto error = candidate.freeze(storage, false))
                    return *transfer::move(error);
                active_replacement.emplace(
                    ActiveEntry{DetachedKey(&input), transfer::move(candidate).state});
                prefix = std::addressof(active_replacement->state);
            }
        }
        // Inspect uses disposable candidates. A failed or inspection-only
        // successor does not displace the exact previous encoded prefix.
        ProjectionDraft<Converter> current{
            use == ProjectionUse::inspect && active_replacement
                ? (*std::exchange(active_replacement, std::nullopt)).state
            : use == ProjectionUse::inspect && replacement && !request->active_input
                ? (*std::exchange(replacement, std::nullopt)).state
                : State(*prefix)};
        if (borrowing)
            adapt_inspection(&current.state, purpose);
        if (auto error = current.populate(config, request))
            return *transfer::move(error);
        auto result = finish(transfer::move(current));
        if (use == ProjectionUse::encode && !preserve_resident &&
            std::holds_alternative<Output>(result)) {
            if (replacement) {
                if constexpr (requires {
                                  Converter::publish_input(config, request, &replacement->state,
                                                           storage, adopted);
                              })
                    if (exchange)
                        Converter::publish_input(config, request, &replacement->state, storage,
                                                 adopted);
                cached_.emplace(*transfer::move(replacement));
                active_.reset();
            } else if (cached_->input && (!cached_->input->receipt ||
                                          !cached_->input->receipt->matches(request->frozen_input)))
                cached_->input->receipt.emplace(request->frozen_input.identity());
            if (active_replacement)
                active_.emplace(*transfer::move(active_replacement));
            else if (!request->active_input)
                active_.reset();
            else if (active_)
                active_->key.receipt.emplace(request->active_input.pin().identity());
        }
        return result;
    }
    template <class Validate, class Prepare>
    ShapeResult<http::Request> encode_with(EndpointConfig const* config, ir::Request const* request,
                                           WireStorage* storage, Validate validate, Prepare prepare,
                                           bool omit_updates, ProjectionPurpose purpose,
                                           ProjectionUse use, bool permit_contiguous) {
        return project<http::Request>(
            config, request, storage, transfer::move(validate), omit_updates, use,
            [config, storage, prepare = transfer::move(prepare)](
                ProjectionDraft<Converter> current) -> ShapeResult<http::Request> {
                auto prepared = current.prepare_http(config, prepare);
                if (std::holds_alternative<Failure>(prepared))
                    return std::get<Failure>(transfer::move(prepared));
                auto lower = std::get<0>(transfer::move(prepared));
                ProjectedBody body{std::exchange(current.root, {})};
                auto splices = Converter::projection_splices(transfer::move(current).state);
                auto manifest = body.assemble(splices, storage);
                if (std::holds_alternative<Failure>(manifest))
                    return std::get<Failure>(transfer::move(manifest));
                lower.chunk_body.emplace(std::get<0>(transfer::move(manifest)));
                return lower;
            },
            purpose, permit_contiguous);
    }
    template <class Validate>
    ShapeResult<http::Request> encode(EndpointConfig const* config, ir::Request const* request,
                                      bool streaming, WireStorage* storage, Validate validate,
                                      EvidenceDraft* evidence, bool permit_contiguous) {
        return encode_with(
            config, request, storage, transfer::move(validate),
            [streaming, request, evidence, storage](EndpointConfig const* c, State* current,
                                                    ir::Json* root) -> ShapeResult<http::Request> {
                if (auto error = finalize(c, request, current, root, evidence, storage))
                    return *transfer::move(error);
                return Converter::prepare_http(c, root, streaming);
            },
            false, ProjectionPurpose::ordinary, ProjectionUse::encode, permit_contiguous);
    }
};
}
