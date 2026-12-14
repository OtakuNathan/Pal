#pragma once
#include "search_rank.hpp"
namespace portal::pal_live {
class ExecutionSearchRank {
    const ::pal::native_v1::execution::search::Index index_;

  public:
    explicit ExecutionSearchRank(::pal::native_v1::execution::search::Manifest manifest)
        : index_(std::move(manifest)) {}
    ::pal::native_v1::execution::CatalogBuild build_receipt() const noexcept {
        return index_.build_receipt();
    }
    ::pal::native_v1::execution::search::Plan
    keywords(::pal::native_v1::execution::search::Query query) const {
        return index_.keywords(std::move(query));
    }
    ::pal::native_v1::execution::search::Plan
    domain_rank(::pal::native_v1::execution::search::Query query) const {
        return index_.domain(std::move(query));
    }
};
}
