#pragma once
#include "pal_native/model_types.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <iterator>
#include <span>
#include <stdexcept>

namespace pal::native_v1::model::shapes {

// Derived wire bytes never own the history cut. A splice is a borrowed
// view over immutable chunk refs, scoped to one owner-loop assembly.
enum class SpliceKind { array, string };
struct ItemSeamView {
    SpliceKind kind;
    std::string_view field;
    std::span<http::UploadChunk const> prefix;
    std::optional<http::UploadChunk> trailing;
};
struct WireSplice {
    std::string_view field;
    SpliceKind kind;
    std::span<http::UploadChunk const> prefix;
    std::optional<ItemSeamView> first_item;
};
struct WireStorageRejected : std::runtime_error {
    using std::runtime_error::runtime_error;
};
inline http::UploadChunk seal_bytes(WireStorage& storage, std::string bytes) {
    auto sealed = storage.seal(std::move(bytes));
    if (!sealed)
        throw WireStorageRejected("wire storage refused to seal chunk");
    return sealed;
}

class WireWriter {
    WireStorage& storage_;
    std::string pending_;
    std::vector<http::UploadChunk> chunks_;
    void key(std::string_view name) {
        pending_ += ir::Json(std::string(name)).dump();
        pending_.push_back(':');
    }

  public:
    explicit WireWriter(WireStorage& storage) : storage_(storage) {}
    void text(std::string_view value) {
        pending_.append(value);
    }
    void json(ir::Json const& value) {
        pending_ += value.dump();
    }
    void flush() {
        if (!pending_.empty()) {
            chunks_.push_back(seal_bytes(storage_, std::move(pending_)));
            pending_.clear();
        }
    }
    void existing(std::span<http::UploadChunk const> refs) {
        if (refs.empty())
            return;
        flush();
        chunks_.insert(chunks_.end(), refs.begin(), refs.end());
    }
    void existing(http::UploadChunk const& ref) {
        flush();
        chunks_.push_back(ref);
    }
    void string_value(ir::Json const& tail, std::span<http::UploadChunk const> prefix,
                      std::optional<http::UploadChunk> const& trailing = {}) {
        if (!tail.is_string())
            throw ir::SchemaError("wire string splice type");
        text("\"");
        existing(prefix);
        auto suffix = tail.dump();
        pending_.append(suffix, 1, suffix.size() - 2);
        if (trailing)
            existing(*trailing);
        text("\"");
    }
    void item(ir::Json const& value, std::optional<ItemSeamView> seam = {}) {
        if (!seam || (seam->prefix.empty() && !seam->trailing)) {
            json(value);
            return;
        }
        if (!value.is_object() || !value.contains(seam->field))
            throw ir::SchemaError("missing wire seam field");
        text("{");
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first)
                text(",");
            first = false;
            key(it.key());
            if (it.key() != seam->field)
                json(*it);
            else if (seam->kind == SpliceKind::array)
                array_value(*it, seam->prefix);
            else
                string_value(*it, seam->prefix, seam->trailing);
        }
        text("}");
    }
    void array_value(ir::Json const& tail, std::span<http::UploadChunk const> prefix,
                     std::optional<ItemSeamView> seam = {}) {
        if (!tail.is_array())
            throw ir::SchemaError("wire array splice type");
        if (seam && tail.empty())
            throw ir::SchemaError("missing wire seam item");
        text("[");
        existing(prefix);
        for (std::size_t i = 0; i < tail.size(); ++i) {
            if (!prefix.empty() || i)
                text(",");
            item(tail[i], i == 0 ? seam : std::nullopt);
        }
        text("]");
    }
    void root(ir::Json const& value, std::span<WireSplice const> splices) {
        if (!value.is_object())
            throw ir::SchemaError("wire root must be object");
        for (auto const& splice : splices)
            if ((!splice.prefix.empty() || splice.first_item) && !value.contains(splice.field))
                throw ir::SchemaError("missing frozen wire field");
        text("{");
        bool first = true;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!first)
                text(",");
            first = false;
            key(it.key());
            auto found = std::find_if(splices.begin(), splices.end(),
                                      [&](auto const& s) { return s.field == it.key(); });
            if (found == splices.end() || (found->prefix.empty() && !found->first_item))
                json(*it);
            else if (found->kind == SpliceKind::array)
                array_value(*it, found->prefix, found->first_item);
            else
                string_value(*it, found->prefix);
        }
        text("}");
    }
    std::vector<http::UploadChunk> finish() && {
        flush();
        return std::move(chunks_);
    }
};

inline void freeze_array_values(std::vector<http::UploadChunk>& out, std::size_t& frozen_count,
                                ir::Json const& values, std::size_t count, WireStorage& storage) {
    if (!count)
        return;
    if (count > std::numeric_limits<std::size_t>::max() - frozen_count)
        throw ir::SchemaError("wire item count overflow");
    std::string bytes;
    for (std::size_t i = 0; i < count; ++i) {
        if (frozen_count || i)
            bytes.push_back(',');
        bytes += values[i].dump();
    }
    out.push_back(seal_bytes(storage, std::move(bytes)));
    frozen_count += count;
}

struct WireArray {
    struct Seam {
        SpliceKind kind;
        std::vector<http::UploadChunk> frozen;
        std::size_t blocks = 0;
        bool nonblank = false; // string prefix has a non-whitespace character
        std::optional<http::UploadChunk> trailing;
        ItemSeamView view() const noexcept {
            return {kind, "content", frozen, trailing};
        }
    };
    std::vector<http::UploadChunk> frozen;
    std::size_t frozen_items = 0;
    ir::Json tail = ir::Json::array();
    std::optional<Seam> seam;
    bool empty() const noexcept {
        return !frozen_items && tail.empty();
    }
    std::optional<ItemSeamView> seam_view() const noexcept {
        return seam ? std::optional<ItemSeamView>(seam->view()) : std::nullopt;
    }

    void freeze(WireStorage& storage, bool keep_last = false, bool string_seam = false) {
        auto count = tail.size() - (keep_last && !tail.empty() ? 1 : 0);
        if (count) {
            if (count > std::numeric_limits<std::size_t>::max() - frozen_items)
                throw ir::SchemaError("wire item count overflow");
            if (!seam)
                freeze_array_values(frozen, frozen_items, tail, count, storage);
            else {
                // Close the previous open item without re-reading its
                // immutable content bytes. Its existing chunks become
                // ordinary prefix chunks with only small new delimiters.
                WireWriter writer(storage);
                for (std::size_t i = 0; i < count; ++i) {
                    if (frozen_items || i)
                        writer.text(",");
                    writer.item(tail[i], i == 0 ? seam_view() : std::nullopt);
                }
                auto pieces = std::move(writer).finish();
                frozen.insert(frozen.end(), std::make_move_iterator(pieces.begin()),
                              std::make_move_iterator(pieces.end()));
                frozen_items += count;
            }
            seam.reset();
        }
        if (!keep_last || tail.empty()) {
            tail = ir::Json::array();
            seam.reset();
            return;
        }
        auto last = std::move(tail.back());
        tail = ir::Json::array();
        if (last.contains("content") && last.at("content").is_array()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::array, {}, 0, false, {}});
            if (seam->kind != SpliceKind::array)
                throw ir::SchemaError("wire seam changed kind");
            auto& content = last.at("content");
            freeze_array_values(seam->frozen, seam->blocks, content, content.size(), storage);
            content = ir::Json::array();
        } else if (string_seam && last.contains("content") && last.at("content").is_string()) {
            if (!seam)
                seam.emplace(Seam{SpliceKind::string, {}, 0, false, {}});
            if (seam->kind != SpliceKind::string)
                throw ir::SchemaError("wire seam changed kind");
            auto& content = last.at("content").get_ref<std::string&>();
            if (!content.empty()) {
                if (seam->trailing)
                    throw ir::SchemaError("untrimmed system seam changed");
                auto end = content.find_last_not_of(" \t\r\n\v\f");
                // Trailing whitespace is independently sealed so the
                // shape can discard that ref on a merge, without
                // examining or copying the previous system bytes.
                auto length =
                    end == std::string::npos ? (seam->nonblank ? 0 : content.size()) : end + 1;
                auto seal_string = [&](std::string_view part) {
                    auto encoded = ir::Json(std::string(part)).dump();
                    return seal_bytes(storage, encoded.substr(1, encoded.size() - 2));
                };
                if (length)
                    seam->frozen.push_back(
                        seal_string(std::string_view(content).substr(0, length)));
                if (length < content.size())
                    seam->trailing = seal_string(std::string_view(content).substr(length));
                if (end != std::string::npos)
                    seam->nonblank = true;
                content.clear();
            }
        } else
            seam.reset();
        tail.push_back(std::move(last));
    }
    WireSplice splice(std::string_view field) const noexcept {
        return {field, SpliceKind::array, frozen, seam_view()};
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
    void freeze(WireStorage& storage) {
        if (tail.empty())
            return;
        auto encoded = ir::Json(tail).dump();
        frozen.push_back(seal_bytes(storage, encoded.substr(1, encoded.size() - 2)));
        tail.clear();
    }
    WireSplice splice(std::string_view field) const noexcept {
        return {field, SpliceKind::string, frozen, {}};
    }
};

// Assemble only the root, current R and necessary small delimiters. Prefix
// content and the open item's already frozen blocks are just borrowed refs.
inline http::ChunkBody assemble_wire(ir::Json const& root, std::span<WireSplice const> splices,
                                     WireStorage& storage) {
    WireWriter writer(storage);
    writer.root(root, splices);
    return {std::move(writer).finish()};
}

template <class Converter> class ProjectionCache {
    using State = typename Converter::ProjectionState;
    struct Entry {
        ir::FrozenLeftRef source;
        State state;
    };
    static_assert(std::is_nothrow_move_constructible_v<Entry>);
    std::optional<Entry> cached_;

  public:
    template <class Validate>
    http::Request encode(EndpointConfig const& config, ir::Request const& request, bool streaming,
                         WireStorage& storage, Validate&& validate) {
        if (!request.left)
            throw ir::SchemaError("missing frozen projection source");
        std::optional<Entry> replacement;
        if (!cached_ || cached_->source != request.left) {
            // Immutable identity proves ancestry; the owner stamp alone
            // never grants reuse for a changed/reconstructed value.
            std::vector<ir::FrozenLeftRef> additions;
            auto cursor = request.left;
            while (cursor && (!cached_ || cursor != cached_->source)) {
                additions.push_back(cursor);
                cursor = cursor->read([](ir::FrozenLeftData const& data) { return data.parent; });
            }
            State candidate = cursor && cached_ ? cached_->state : State{};
            for (auto it = additions.rbegin(); it != additions.rend(); ++it)
                (*it)->read([&](ir::FrozenLeftData const& data) {
                    validate(data.segment);
                    Converter::append_projection(config, candidate, *data.segment);
                    Converter::freeze_projection(candidate, storage);
                });
            replacement.emplace(Entry{request.left, std::move(candidate)});
        }
        State current = replacement ? replacement->state : cached_->state;
        Converter::append_projection(config, current, *request.messages);
        auto root = Converter::projection_payload(config, request, current);
        auto lower = Converter::prepare_http(config, root, streaming);
        auto splices = Converter::projection_splices(current);
        lower.chunk_body = assemble_wire(root, splices, storage);
        // Even a failed R/policy/root assembly must retain the last valid
        // projection. This is a derived cache, not history admission.
        if (replacement)
            cached_.emplace(std::move(*replacement));
        return lower;
    }
};
} // namespace pal::native_v1::model::shapes
