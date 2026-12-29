#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
#include "pal_native/ir_ref.hpp"
#endif

struct evp_md_ctx_st;

namespace pal::native_v1::turn_guard {
enum class Kind : std::uint8_t { ok, repeat, oscillation, invalid_configuration };
struct Policy {
    std::size_t repeat = 3;
    std::size_t oscillation = 4;
};
struct Stamp {
    std::string signature, fingerprint;
};
struct Observation {
    std::string turn;
    std::vector<Stamp> stamps;
};
struct Verdict {
    Kind kind = Kind::ok;
    bool last_repeated = false;
    std::vector<std::string> matched;
};
// Canonical open JSON bytes are authored by the facade. They retain the
// original Python number spelling, key ordering and extension semantics;
// fixed strings are escaped directly into the SHA-256 stream here.
struct CanonicalJson {
    std::string bytes;
};
struct ResultFields {
    bool ok;
    CanonicalJson structured;
    std::string text;
};
using AuthoredResult = std::variant<CanonicalJson, ResultFields>;
struct AuthoredObservation {
    std::string turn, tool_name, provider_id;
    CanonicalJson args;
    AuthoredResult result;
};
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
struct AcceptedObservation {
    std::string turn;
    ir::ResponseRef response;
    std::size_t part_index;
    std::string call_id, provider_id;
    AuthoredResult result;
};
#endif
enum class DigestCode : std::uint8_t {
    ok,
    invalid_text,
    invalid_canonical,
    unavailable,
    invalid_locator
};
struct AuthoredVerdict {
    DigestCode code = DigestCode::ok;
    Verdict verdict;
};
struct DigestContextDeleter {
    void operator()(evp_md_ctx_st*) const noexcept;
};
// A rolling data structure, not a parallel turn-lifecycle machine. The
// external turn owner admits observations and retires each turn's window.
class Guard final {
    class Window final {
        const std::size_t max_;
        std::vector<Stamp> data_;
        std::size_t next_ = 0;
        std::size_t index(std::size_t offset) const noexcept;
        bool same(std::size_t left, std::size_t right) const noexcept;
        Verdict matched(Kind kind, std::size_t length) const;

      public:
        explicit Window(std::size_t max) noexcept : max_(max) {}
        void append(Stamp stamp) noexcept;
        bool last_repeated() const noexcept;
        Verdict evaluate(Policy policy) const noexcept;
    };
    const Policy policy_;
    const std::size_t capacity_;
    std::unordered_map<std::string, Window> turns_;
    std::unique_ptr<evp_md_ctx_st, DigestContextDeleter> digest_;
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
    std::optional<std::vector<std::size_t>> key_order_{std::in_place};
#endif
    AuthoredVerdict publish(std::string turn, DigestCode code, Stamp stamp) noexcept;

  public:
    explicit Guard(Policy policy) noexcept;
    Guard(Guard const&) = delete;
    Guard& operator=(Guard const&) = delete;
    [[nodiscard]] bool valid() const noexcept;
    Verdict observe(Observation observation) noexcept;
    [[nodiscard]] AuthoredVerdict observe_authored(AuthoredObservation observation) noexcept;
#ifdef PAL_NATIVE_HISTORY_PAYLOAD
    [[nodiscard]] AuthoredVerdict observe_accepted(AcceptedObservation observation) noexcept;
#endif
    [[nodiscard]] bool repeated(std::string turn) const noexcept;
    void clear(std::string turn) noexcept;
};
}
