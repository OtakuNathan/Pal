#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pal::native_v1::persistence::archive {
// Read-only durable identity facts, never dialogue body or filesystem effects.
using RecordKey = std::pair<std::string, std::string>;
enum class Kind { compact, reset };
enum class State { prepared, committed };
struct Batch {
  Kind kind{};
  State state{};
  std::string operation_id, source;
  std::optional<std::string> target;
  std::vector<std::string> message_ids;
};
struct Query {
  std::string incarnation;
  std::vector<RecordKey> live;
  std::vector<std::string> compact_ids;
  std::vector<Batch> batches;
};
enum class Disposition { publish, retire_covered, verify_published, overlap };
struct Decision {
  std::size_t index{};
  Disposition disposition{};
};
enum class Code { ok, invalid };
struct Receipt {
  Code code = Code::ok;
  std::vector<Decision> decisions;
};
// Pure classification over one persisted snapshot. No state transition or I/O.
[[nodiscard]] Receipt plan(Query query) noexcept;
}
