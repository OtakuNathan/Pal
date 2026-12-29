#pragma once
#include "../include/pal_native/port.hpp"
#include <memory>
#include <string>
#include <string_view>

namespace pal::native_v1::memory::swap_facet {
// Only detached provider effects. Neither the job nor its phase crosses
// this boundary; source/candidate identities are rechecked by the owner.
enum class Kind { describe, prepare, replay, lexical, bind };
enum class Code { complete, refused, unconfirmed };
struct Request {
    Kind kind;
    std::string candidate, payload;
};
struct Reply {
    Code code = Code::refused;
    std::string provider, generation, profile, payload, diagnostic;
    bool confirms(std::string_view expected_provider,
                  std::string_view expected_generation) const noexcept {
        return code == Code::complete && provider == expected_provider &&
               generation == expected_generation && diagnostic.empty();
    }
};
struct Source {
    std::string root, provider, generation;
    bool matches(Source const* other) const noexcept {
        return root == other->root && provider == other->provider &&
               generation == other->generation;
    }
};
struct Binding {
    Source source;
    std::string target;
    bool matches(std::string_view root, std::string_view provider, std::string_view generation,
                 std::string_view destination) const noexcept {
        return source.root == root && source.provider == provider &&
               source.generation == generation && target == destination;
    }
    bool matches(Binding const* other) const noexcept {
        return source.matches(&other->source) && target == other->target;
    }
};
class Operation {
    struct Operations {
        Binding (*binding)(Operation const*) noexcept;
        Reply (*invoke)(Operation*, Request) noexcept;

        void (*destroy)(Operation*) noexcept;
    };
    Operations const* const ops_;
    template <class, class> friend class port::Instance;
    friend struct port::Release<Operation>;
    explicit Operation(Operations const* ops) noexcept : ops_(ops) {}
    ~Operation() = default;
    template <class Box> static consteval Operations bind() {
        using Impl = typename Box::Target;
        return {Box::template method<&Impl::binding>(), Box::template method<&Impl::invoke>(),
                Box::destroy};
    }

  public:
    Operation(Operation const&) = delete;
    Operation& operator=(Operation const&) = delete;
    Binding binding() const noexcept {
        return ops_->binding(this);
    }
    Reply invoke(Request request) noexcept {
        return ops_->invoke(this, transfer::move(request));
    }
};
}
