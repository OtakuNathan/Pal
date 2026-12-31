#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::plugins::offline {
// Stable diagnostic values exposed by the offline llm command.
enum class RoleQuiescence { stopped, live, unverified };
enum class RoleHistoryCode { ok, database, schema, key, envelope, authentication, history, artifact, quiescence };
struct RoleHistoryFailure {
  RoleHistoryCode code;
  int system{};
};
enum class RoleLeaseCode { inspection, lock, busy, present, replaced };
struct RoleLeaseFailure {
  RoleLeaseCode code;
  int system{};
  int cleanup{};
};
struct UsageEvidence {
  std::vector<std::string> conflicts;
  std::optional<RoleHistoryFailure> failure;
  std::optional<RoleQuiescence> quiescence;
  bool checked{};
  bool blocked() const noexcept { return failure.has_value() || !conflicts.empty(); }
};

// The offline device owns its private store and lock protocol even if no
// process is mounted. Keep this owner alive through the catalogue transaction.
class RoleLifecycleLease;
class EndpointUsage final {
  std::filesystem::path root_;
  std::unique_ptr<RoleLifecycleLease> lease_;
  explicit EndpointUsage(std::filesystem::path);

public:
  ~EndpointUsage();
  EndpointUsage(EndpointUsage&&) noexcept;
  [[nodiscard]] static std::optional<EndpointUsage> open(std::filesystem::path);
  [[nodiscard]] UsageEvidence inspect(std::vector<std::string> affected);
  [[nodiscard]] std::optional<RoleLeaseFailure> fence();
  [[nodiscard]] int close() noexcept;
};
}
