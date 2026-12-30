#pragma once

#include "pal_native/transfer.hpp"
#include "pal_native/storage/owner.hpp"
#if __has_include(<flux_foundry/memory/lite_ptr.h>)
#include <flux_foundry/memory/lite_ptr.h>
#else
#include <memory/lite_ptr.h>
#endif
#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace pal::native_v1::http {

class Pool;
class UploadArena;
// The resident creates the immutable control block. A shape image can own
// and forward refs without installing an image-local destruction callback.
class UploadChunk {
    // Exactly one allocation owns the payload. A view keeps the allocation
    // alive, never a mutable position or a callback into a shape image.
    struct Backing {
        const std::string text;
        const std::unique_ptr<char[]> arena;
        explicit Backing(std::string bytes) noexcept : text(transfer::move(bytes)) {}
        explicit Backing(std::unique_ptr<char[]> bytes) noexcept : arena(transfer::move(bytes)) {}
        char const* data() const noexcept {
            return arena ? arena.get() : text.data();
        }
    };
    using Storage = flux_foundry::lite_ptr<Backing>;
    Storage bytes_;
    std::size_t offset_ = 0, size_ = 0;
    bool utf8_proved_ = false;
    explicit UploadChunk(std::string text) noexcept : UploadChunk(transfer::move(text), false) {}
    UploadChunk(std::string text, bool proved) noexcept
        : bytes_(flux_foundry::in_place, transfer::move(text)),
          size_(bytes_ ? bytes_->text.size() : 0), utf8_proved_(proved) {}
    UploadChunk(Storage bytes, std::size_t offset, std::size_t size, bool proved) noexcept
        : bytes_(transfer::move(bytes)), offset_(offset), size_(size), utf8_proved_(proved) {}
    friend class Pool;
    friend class UploadArena;

  public:
    UploadChunk() noexcept = default;
    void reset() noexcept {
        bytes_.release();
        size_ = 0;
        offset_ = 0;
        utf8_proved_ = false;
    }
    explicit operator bool() const noexcept {
        return bool(bytes_);
    }
    std::string_view bytes() const noexcept {
        return bytes_ ? std::string_view(bytes_->data() + offset_, size_) : std::string_view{};
    }
    // Narrow this owning pin without modifying the shared upload allocation.
    [[nodiscard]] bool remove_prefix(std::size_t count) noexcept {
        if (!bytes_ || count > size_)
            return false;
        offset_ += count;
        size_ -= count;
        if (size_ && (static_cast<unsigned char>(bytes_->data()[offset_]) & 0xc0) == 0x80)
            utf8_proved_ = false;
        return true;
    }
    // A zero-copy child owns the same resident control block. The checked
    // coordinates are relative to this pin, not its full backing allocation.
    [[nodiscard]] std::optional<UploadChunk> slice(std::size_t offset,
                                                   std::size_t size) const noexcept {
        if (!bytes_ || offset > size_ || size > size_ - offset)
            return {};
        auto boundary = [this](std::size_t position) noexcept {
            return position == size_ ||
                   (static_cast<unsigned char>(bytes_->data()[offset_ + position]) & 0xc0) != 0x80;
        };
        bool proof = utf8_proved_ && boundary(offset) && boundary(offset + size);
        return UploadChunk(bytes_, offset_ + offset, size, proof);
    }
    [[nodiscard]] bool utf8_proved() const noexcept {
        return bool(bytes_) && utf8_proved_;
    }
    [[nodiscard]] bool shares_backing(UploadChunk other) const noexcept {
        return bytes_ && bytes_ == other.bytes_;
    }
    friend bool operator==(UploadChunk a, UploadChunk b) noexcept {
        return a.bytes_ == b.bytes_ && a.offset_ == b.offset_ && a.size_ == b.size_;
    }
};
// Fixed-address, owner-affine append storage. Only the Model owner mutates
// used_. A published range owns the resident allocation and is never written
// again; readers do not consult used_. Grow by minting a replacement arena.
class UploadArena {
    UploadChunk::Storage bytes_;
    std::size_t capacity_, used_ = 0;

  public:
    UploadArena(std::unique_ptr<char[]> bytes, std::size_t capacity) noexcept
        : bytes_(flux_foundry::in_place, transfer::move(bytes)),
          capacity_(bytes_ && bytes_->arena ? capacity : 0) {}
    UploadArena(UploadArena const&) = delete;
    UploadArena& operator=(UploadArena const&) = delete;
    std::size_t capacity() const noexcept {
        return capacity_;
    }
    std::size_t used() const noexcept {
        return used_;
    }
    bool extends(UploadChunk prefix) const noexcept {
        return bytes_ && bytes_->arena && prefix.bytes_ == bytes_ && prefix.offset_ <= used_ &&
               prefix.size_ == used_ - prefix.offset_;
    }
    [[nodiscard]] UploadChunk append(std::span<UploadChunk const> parts) noexcept {
        return append(parts, nullptr);
    }
    [[nodiscard]] UploadChunk append(std::span<UploadChunk const> parts,
                                     UploadChunk const* prefix) noexcept {
        if (!bytes_ || !bytes_->arena || (prefix && !extends(*prefix)))
            return {};
        std::size_t length = 0;
        bool utf8 = !prefix || prefix->utf8_proved();
        for (auto it = parts.begin(); it != parts.end(); ++it) {
            if (!*it || it->size_ > capacity_ - used_ - length)
                return {};
            length += it->size_;
            utf8 = utf8 && it->utf8_proved();
        }
        const auto offset = prefix ? prefix->offset_ : used_;
        for (auto it = parts.begin(); it != parts.end(); ++it) {
            const auto view = it->bytes();
            if (!view.empty())
                std::memcpy(bytes_->arena.get() + used_, view.data(), view.size());
            used_ += view.size();
        }
        return UploadChunk(bytes_, offset, used_ - offset, utf8);
    }
};
struct ChunkBody {
    std::vector<UploadChunk> chunks;
};

// An insertion belongs to one exact immutable source pin. The byte offset
// is within that pin; stale coordinates cannot splice a replacement value.
struct UploadInsertion {
    std::size_t chunk_index, offset;
    UploadChunk source, inserted;
    [[nodiscard]] auto position() const noexcept {
        return std::pair{chunk_index, offset};
    }
};
enum class UploadPatchError { unsealed, stale_source, invalid_offset, unordered, overflow };
using UploadPatchResult = std::variant<ChunkBody, UploadPatchError>;
// Apply to the caller's uncommitted body. Check every pin and position
// before taking the original vector, then construct the new slices in order.
[[nodiscard]] inline std::optional<UploadPatchError>
insert_upload_chunks_into(std::vector<UploadChunk>* chunks,
                          std::span<UploadInsertion const> patches) {
    for (auto it = chunks->begin(); it != chunks->end(); ++it)
        if (!*it)
            return UploadPatchError::unsealed;
    if (patches.empty())
        return {};
    if (patches.size() > (chunks->max_size() - chunks->size()) / 2)
        return UploadPatchError::overflow;
    for (std::size_t i = 0; i < patches.size(); ++i) {
        auto const* patch = &patches[i];
        if (!patch->source || !patch->inserted)
            return UploadPatchError::unsealed;
        if (patch->chunk_index >= chunks->size() || patch->source != (*chunks)[patch->chunk_index])
            return UploadPatchError::stale_source;
        if (patch->offset > patch->source.bytes().size())
            return UploadPatchError::invalid_offset;
        if (i > 0) {
            auto const* previous = &patches[i - 1];
            if (patch->position() <= previous->position())
                return UploadPatchError::unordered;
        }
    }
    auto source = std::exchange(*chunks, {});

    chunks->reserve(source.size() + 2 * patches.size());
    std::size_t next = 0;
    for (std::size_t i = 0; i < source.size(); ++i) {
        auto chunk = std::exchange(source[i], {});
        if (next == patches.size() || patches[next].chunk_index != i) {
            chunks->push_back(transfer::move(chunk));
            continue;
        }
        std::size_t cursor = 0;
        while (next < patches.size() && patches[next].chunk_index == i) {
            const auto patch = next++;
            if (patches[patch].offset != cursor) {
                auto slice = chunk.slice(cursor, patches[patch].offset - cursor);
                if (!slice)
                    return UploadPatchError::invalid_offset;
                chunks->push_back(*transfer::move(slice));
            }
            chunks->push_back(patches[patch].inserted);
            cursor = patches[patch].offset;
        }
        if (cursor != chunk.bytes().size()) {
            auto slice = chunk.slice(cursor, chunk.bytes().size() - cursor);
            if (!slice)
                return UploadPatchError::invalid_offset;
            chunks->push_back(*transfer::move(slice));
        }
    }
    return {};
}
[[nodiscard]] inline UploadPatchResult
insert_upload_chunks(ChunkBody source, std::span<UploadInsertion const> patches) {
    if (auto error = insert_upload_chunks_into(&source.chunks, patches))
        return *error;
    return source;
}

} // namespace pal::native_v1::http
