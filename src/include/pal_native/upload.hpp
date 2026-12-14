#pragma once

#include <cstddef>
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
// The resident creates the immutable control block. A shape image can own
// and forward refs without installing an image-local destruction callback.
class UploadChunk {
    std::shared_ptr<const std::string> bytes_;
    std::size_t offset_ = 0, size_ = 0;
    bool utf8_proved_ = false;
    explicit UploadChunk(std::shared_ptr<const std::string> bytes,
                         bool utf8_proved = false) noexcept
        : bytes_(std::move(bytes)), size_(bytes_ ? bytes_->size() : 0), utf8_proved_(utf8_proved) {}
    UploadChunk(std::shared_ptr<const std::string> bytes, std::size_t offset, std::size_t size,
                bool utf8_proved) noexcept
        : bytes_(std::move(bytes)), offset_(offset), size_(size), utf8_proved_(utf8_proved) {}
    friend class Pool;

  public:
    UploadChunk() noexcept = default;
    explicit operator bool() const noexcept {
        return bool(bytes_);
    }
    std::string_view bytes() const noexcept {
        return bytes_ ? std::string_view(bytes_->data() + offset_, size_) : std::string_view{};
    }
    // A zero-copy child owns the same resident control block. The checked
    // coordinates are relative to this pin, not its full backing allocation.
    [[nodiscard]] std::optional<UploadChunk> slice(std::size_t offset,
                                                   std::size_t size) const noexcept {
        if (!bytes_ || offset > size_ || size > size_ - offset)
            return {};
        auto boundary = [this](std::size_t position) noexcept {
            return position == size_ ||
                   (static_cast<unsigned char>((*bytes_)[offset_ + position]) & 0xc0) != 0x80;
        };
        bool proof = utf8_proved_ && boundary(offset) && boundary(offset + size);
        return UploadChunk(bytes_, offset_ + offset, size, proof);
    }
    [[nodiscard]] bool utf8_proved() const noexcept {
        return bool(bytes_) && utf8_proved_;
    }
    [[nodiscard]] bool shares_backing(UploadChunk const& other) const noexcept {
        return bytes_ && bytes_ == other.bytes_;
    }
    friend bool operator==(UploadChunk const& a, UploadChunk const& b) noexcept {
        return a.bytes_ == b.bytes_ && a.offset_ == b.offset_ && a.size_ == b.size_;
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
};
enum class UploadPatchError { unsealed, stale_source, invalid_offset, unordered, overflow };
using UploadPatchResult = std::variant<ChunkBody, UploadPatchError>;
[[nodiscard]] inline UploadPatchResult
insert_upload_chunks(ChunkBody source, std::span<UploadInsertion const> patches) {
    for (auto const& chunk : source.chunks)
        if (!chunk)
            return UploadPatchError::unsealed;
    if (patches.empty())
        return source;
    if (patches.size() > (source.chunks.max_size() - source.chunks.size()) / 2)
        return UploadPatchError::overflow;
    for (std::size_t i = 0; i < patches.size(); ++i) {
        auto const& patch = patches[i];
        if (!patch.source || !patch.inserted)
            return UploadPatchError::unsealed;
        if (patch.chunk_index >= source.chunks.size() ||
            patch.source != source.chunks[patch.chunk_index])
            return UploadPatchError::stale_source;
        if (patch.offset > patch.source.bytes().size())
            return UploadPatchError::invalid_offset;
        if (i > 0) {
            auto const& previous = patches[i - 1];
            if (patch.chunk_index < previous.chunk_index ||
                (patch.chunk_index == previous.chunk_index && patch.offset <= previous.offset))
                return UploadPatchError::unordered;
        }
    }
    ChunkBody result;
    result.chunks.reserve(source.chunks.size() + 2 * patches.size());
    std::size_t next = 0;
    for (std::size_t i = 0; i < source.chunks.size(); ++i) {
        auto& chunk = source.chunks[i];
        if (next == patches.size() || patches[next].chunk_index != i) {
            result.chunks.push_back(std::move(chunk));
            continue;
        }
        std::size_t cursor = 0;
        while (next < patches.size() && patches[next].chunk_index == i) {
            auto const& patch = patches[next++];
            if (patch.offset != cursor) {
                auto slice = chunk.slice(cursor, patch.offset - cursor);
                if (!slice)
                    return UploadPatchError::invalid_offset;
                result.chunks.push_back(std::move(*slice));
            }
            result.chunks.push_back(patch.inserted);
            cursor = patch.offset;
        }
        if (cursor != chunk.bytes().size()) {
            auto slice = chunk.slice(cursor, chunk.bytes().size() - cursor);
            if (!slice)
                return UploadPatchError::invalid_offset;
            result.chunks.push_back(std::move(*slice));
        }
    }
    return result;
}

} // namespace pal::native_v1::http
