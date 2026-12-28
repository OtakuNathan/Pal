#pragma once
#include "pal_native/upload.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <span>

namespace pal::native_v1::http::detail {

// The transfer owns this cursor, never the history root. Copying bytes into
// libcurl's input buffer releases only the transfer's consumed refs; it is
// not a network delivery or provider acceptance receipt.
enum class UploadCode { ok, unsealed, overflow };
class UploadCursor {
    std::vector<UploadChunk> chunks_;
    std::size_t index_ = 0, offset_ = 0, total_ = 0, consumed_ = 0;
    UploadCode code_ = UploadCode::ok;

  public:
    explicit UploadCursor(ChunkBody body) noexcept : chunks_(transfer::move(body).chunks) {
        for (auto chunk = chunks_.begin(); chunk != chunks_.end(); ++chunk) {
            if (!*chunk) {
                code_ = UploadCode::unsealed;
                return;
            }
            if (chunk->bytes().size() > std::numeric_limits<std::size_t>::max() - total_) {
                code_ = UploadCode::overflow;
                return;
            }
            total_ += chunk->bytes().size();
        }
    }
    UploadCursor(UploadCursor const&) = delete;
    UploadCursor& operator=(UploadCursor const&) = delete;
    UploadCode status() const noexcept {
        return code_;
    }
    std::size_t size() const noexcept {
        return total_;
    }
    std::size_t consumed() const noexcept {
        return consumed_;
    }
    std::size_t read(std::span<char> destination) noexcept {
        if (code_ != UploadCode::ok)
            return 0;
        std::size_t written = 0;
        while (index_ < chunks_.size()) {
            auto bytes = chunks_[index_].bytes();
            if (offset_ == bytes.size()) {
                chunks_[index_++].reset();
                offset_ = 0;
                continue;
            }
            if (written == destination.size())
                break;
            auto n = std::min(destination.size() - written, bytes.size() - offset_);
            std::memcpy(destination.data() + written, bytes.data() + offset_, n);
            offset_ += n;
            written += n;
            consumed_ += n;
        }
        return written;
    }
};

} // namespace pal::native_v1::http::detail
