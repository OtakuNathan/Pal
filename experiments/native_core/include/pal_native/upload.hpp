#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::http {

class Pool;
// The resident creates the immutable control block. A shape image can own
// and forward refs without installing an image-local destruction callback.
class UploadChunk {
  std::shared_ptr<const std::string> bytes_;
  explicit UploadChunk(std::shared_ptr<const std::string> bytes) noexcept : bytes_(std::move(bytes)) {}
  friend class Pool;

public:
  UploadChunk() noexcept = default;
  explicit operator bool() const noexcept { return bool(bytes_); }
  std::string_view bytes() const noexcept { return bytes_ ? std::string_view(*bytes_) : std::string_view{}; }
  friend bool operator==(UploadChunk const&, UploadChunk const&) = default;
};
struct ChunkBody {
  std::vector<UploadChunk> chunks;
};

} // namespace pal::native_v1::http
