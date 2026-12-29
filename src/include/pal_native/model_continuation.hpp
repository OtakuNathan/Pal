#pragma once
#include "pal_native/model_instance.hpp"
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
    using Self = ContinuationPolicy;
    struct Operations {
        std::vector<std::string> (*known)(Self const*, std::string) noexcept;
        std::optional<ParentChoice> (*choose)(Self const*, ParentQuery) noexcept;
        bool (*remember)(Self*, ParentRecord) noexcept;
        bool (*stale)(Self const*, ParentRejection) noexcept;
        void (*retire)(Self*, std::string) noexcept;
        void (*destroy)(Self*) noexcept;
    };
    template <class, class> friend class image::Instance;
    friend struct image::Release<Self>;
    Operations const* const ops_;
    explicit ContinuationPolicy(Operations const* ops) noexcept : ops_(ops) {}
    ~ContinuationPolicy() = default;
    template <class Box> static consteval Operations bind() {
        return {[](Self const* self, std::string scope) noexcept {
                    static_assert(noexcept(Box::get(self)->known(std::string{})));
                    return Box::get(self)->known(transfer::move(scope));
                },
                [](Self const* self, ParentQuery query) noexcept {
                    static_assert(noexcept(Box::get(self)->choose(ParentQuery{})));
                    return Box::get(self)->choose(transfer::move(query));
                },
                [](Self* self, ParentRecord record) noexcept {
                    static_assert(noexcept(Box::get(self)->remember(ParentRecord{})));
                    return Box::get(self)->remember(transfer::move(record));
                },
                [](Self const* self, ParentRejection rejection) noexcept {
                    static_assert(noexcept(Box::get(self)->stale(ParentRejection{})));
                    return Box::get(self)->stale(transfer::move(rejection));
                },
                [](Self* self, std::string id) noexcept {
                    static_assert(noexcept(Box::get(self)->retire(std::string{})));
                    return Box::get(self)->retire(transfer::move(id));
                },
                Box::destroy};
    }

  public:
    ContinuationPolicy(ContinuationPolicy const&) = delete;
    ContinuationPolicy& operator=(ContinuationPolicy const&) = delete;
    auto known(std::string scope) const noexcept {
        return ops_->known(this, transfer::move(scope));
    }
    auto choose(ParentQuery query) const noexcept {
        return ops_->choose(this, transfer::move(query));
    }
    bool remember(ParentRecord record) noexcept {
        return ops_->remember(this, transfer::move(record));
    }
    bool stale(ParentRejection rejection) const noexcept {
        return ops_->stale(this, transfer::move(rejection));
    }
    void retire(std::string id) noexcept {
        ops_->retire(this, transfer::move(id));
    }
};
using ContinuationOwner = image::Owner<ContinuationPolicy>;
class ContinuationFactory final {
    using Create = ContinuationOwner (*)() noexcept;
    explicit constexpr ContinuationFactory(Create make) noexcept : create(make) {}

  public:
    Create const create;
    template <class Impl> static consteval ContinuationFactory bind() noexcept {
        return ContinuationFactory(&image::create<ContinuationPolicy, Impl>);
    }
};
using ContinuationAccess = lease::access::shared_access<ContinuationFactory const>;
}
