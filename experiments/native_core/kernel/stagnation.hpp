#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace pal::native_v1::turn_guard {
enum class Kind : std::uint8_t { ok, repeat, oscillation, invalid_configuration };
struct Policy {
  std::size_t repeat = 3;
  std::size_t oscillation = 4;
};
struct Stamp {
  std::string signature, fingerprint;
  bool operator==(Stamp const&) const = default;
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
// A rolling data structure, not a parallel turn-lifecycle machine. The
// external turn owner admits observations and retires each turn's window.
class Guard final {
  class Window final {
    const std::size_t max_;
    std::vector<Stamp> data_;
    std::size_t next_ = 0;
    Stamp const& from_back(std::size_t offset) const noexcept;

  public:
    explicit Window(std::size_t max) noexcept : max_(max) {}
    void append(Stamp stamp) noexcept;
    bool last_repeated() const noexcept;
    Verdict evaluate(Policy policy) const noexcept;
  };
  const Policy policy_;
  const std::size_t capacity_;
  std::unordered_map<std::string, Window> turns_;

public:
  explicit Guard(Policy policy) noexcept;
  Guard(Guard const&) = delete;
  Guard& operator=(Guard const&) = delete;
  [[nodiscard]] bool valid() const noexcept;
  Verdict observe(Observation observation) noexcept;
  [[nodiscard]] bool repeated(std::string turn) const noexcept;
  void clear(std::string turn) noexcept;
};
}
