#pragma once
#include <optional>
#include <string>
#include <variant>

namespace pal::native_v1::model::settings {
enum class Code { ok, unavailable, invalid, storage, stale, busy };
enum class Extent { not_applied, committed, unknown };
struct Reply {
  Code code = Code::ok;
  int sqlite_code = 0, cleanup_code = 0;
  Extent extent = Extent::not_applied;
  std::optional<std::string> value{};
  explicit operator bool() const noexcept { return code == Code::ok; }
};
enum class Kind { active, effort };
struct Key {
  Kind kind;
  std::string endpoint;
};
struct Configure {
  std::string path;
};
struct Read {
  Key key;
};
struct Write {
  Key key;
  std::string value, timestamp;
};
// The database commit owns the comparison AND the two writes, not a
// sequence of independently authorized repository setter calls.
struct Commit {
  std::optional<std::string> expected_active;
  std::string target, effort, timestamp;
};
using Command = std::variant<Configure, Read, Write, Commit>;
}
