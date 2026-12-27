#pragma once
#include <lease/lease.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <cstddef>

namespace pal::native_v1::model {
struct ParentCoordinate {
    std::string message_id;
    std::size_t items;
    std::string digest;
};
struct ParentQuery {
    std::string scope, root_digest;
    std::size_t items;
    std::vector<ParentCoordinate> candidates;
};
struct ParentChoice {
    std::string provider_id;
    ParentCoordinate coordinate;
};
struct ParentRecord {
    std::string scope, root_digest, provider_id;
    ParentCoordinate coordinate;
};
struct ParentRejection {
    unsigned status;
    std::string parent_id, error_status, message;
};
// Lane-owned model state. The codec supplies exact coordinates; the
// model policy selects only a previously witnessed provider parent.
class ContinuationPolicy {
  public:
    virtual std::vector<std::string> known(std::string scope) const noexcept = 0;
    virtual std::optional<ParentChoice> choose(ParentQuery) const noexcept = 0;
    virtual bool remember(ParentRecord) noexcept = 0;
    virtual bool stale(ParentRejection) const noexcept = 0;
    virtual void retire(std::string provider_id) noexcept = 0;
    virtual ~ContinuationPolicy() = default;
};
class ContinuationFactory {
  public:
    virtual std::unique_ptr<ContinuationPolicy> create() const noexcept = 0;
    virtual ~ContinuationFactory() = default;
};
using ContinuationAccess = lease::access::shared_access<ContinuationFactory const>;
}
