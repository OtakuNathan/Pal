#pragma once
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
  public:
    virtual Binding binding() const noexcept = 0;
    virtual Reply invoke(Request) noexcept = 0;
    virtual ~Operation() = default;
};
}
