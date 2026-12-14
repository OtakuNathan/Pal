#pragma once
#include <variant>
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
struct RefreshRow {
    std::string id, document, signature, text;
    bool retry;
};
struct RefreshBatch {
    memory::index_refresh::Request request;
    std::vector<RefreshRow> rows;
    std::size_t dimension = 0;
};
using RefreshPlan = std::variant<memory::index_refresh::Receipt, RefreshBatch>;
using RefreshVectors = std::vector<std::vector<double>>;
struct ReviewedMerge {
    std::string request;
    std::uint64_t revision;
    std::vector<std::pair<std::string, std::uint64_t>> sources;
};
using MergeReceipt = std::optional<std::vector<std::string>>;
enum class PrivateCheck : unsigned { read, queue_missing, verify, bind_space, purge_preview };
struct CandidateAudit {
    PrivateCheck operation;
    std::vector<std::string> expected;
    ArchiveTokenizer tokenize;
};
struct CandidateReceipt {
    bool accepted;
    std::string documents, diagnostic;
};
struct ReviewImageV1 {

    std::size_t size;
    CandidateReceipt (*private_check)(ReviewProviderSelection, CandidateAudit) noexcept;
    MergeReceipt (*private_merge)(ReviewProviderSelection, std::vector<ReviewedMerge>,
                                  ArchiveTokenizer) noexcept;
    std::optional<std::string> (*private_identity)(ReviewProviderSelection) noexcept;
    bool (*private_prepare)(ReviewProviderSelection, bool, ArchiveTokenizer) noexcept;
    std::optional<RefreshBatch> (*private_pending)(ReviewProviderSelection, std::uint32_t) noexcept;
    std::optional<RefreshBatch> (*private_collect)(ReviewProviderSelection, std::uint32_t) noexcept;
    memory::index_refresh::Receipt (*private_publish)(ReviewProviderSelection, RefreshBatch,
                                                      RefreshVectors, std::string) noexcept;
    bool (*private_search)(ReviewProviderSelection, std::string, std::uint64_t,
                           RefreshVectors) noexcept;
    memory::swap_facet::Reply (*generation)(ReviewProviderSelection, memory::swap_facet::Source,
                                            memory::swap_facet::Request, ArchiveTokenizer) noexcept;
    memory::review_coordinator::FacetReply (*review)(ReviewProviderSelection,
                                                     memory::review_coordinator::FacetRequest,
                                                     ArchiveTokenizer) noexcept;
    memory::mutation::Reply (*mutate)(ReviewProviderSelection, memory::mutation::Request,
                                      ArchiveTokenizer) noexcept;
    memory::index_refresh::Receipt (*describe)(ReviewProviderSelection) noexcept;
    RefreshPlan (*prepare)(ReviewProviderSelection, memory::index_refresh::Request) noexcept;
    memory::index_refresh::Receipt (*apply)(ReviewProviderSelection, RefreshBatch, RefreshVectors,
                                            std::string, bool) noexcept;
    std::optional<std::string> (*embedding_input)(ReviewProviderSelection,
                                                  memory::recall::Query) noexcept;
    ReviewBindingProof (*binding)(ReviewProviderSelection) noexcept;
    memory::recall::FacetReply (*search)(ReviewProviderSelection, memory::recall::Query,
                                         ArchiveTokenizer, VectorProbe) noexcept;
    memory::recall::FacetReply (*exact)(ReviewProviderSelection, memory::recall::Query) noexcept;
};
using ReviewImageEntry = ReviewImageV1 const* (*)() noexcept;
}
