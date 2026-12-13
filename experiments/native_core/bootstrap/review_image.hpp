#pragma once
#include "review_provider.hpp"
#include <string_view>
namespace pal::native_v1::bootstrap {
inline bool has_native_review_image(std::string_view module, std::string_view provider) noexcept {
  return module == "pal.plugins.l3.native_review_facade" && provider == "sqlite_vec_l3";
}
// Same-toolchain image boundary. Only the accessor has C linkage.
// No object, SQLite statement or image-owned deleter escapes invoke().
struct VectorSnapshot {
  bool accepted = false, available = false;
  std::string embedding, health, diagnostic;
};
using VectorProbe = std::function<VectorSnapshot(std::string)>;
struct ReviewImageV1 {

  std::size_t size;
  std::optional<std::string> (*embedding_input)(ReviewProviderSelection, memory::recall::Query) noexcept;
  ReviewBindingProof (*binding)(ReviewProviderSelection) noexcept;
  memory::recall::FacetReply (*search)(ReviewProviderSelection, memory::recall::Query, ArchiveTokenizer, VectorProbe) noexcept;
  memory::recall::FacetReply (*exact)(ReviewProviderSelection, memory::recall::Query) noexcept;
};
using ReviewImageEntry = ReviewImageV1 const* (*)() noexcept;
}
