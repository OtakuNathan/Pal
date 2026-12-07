#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pal::native_v1::persistence::archive_outbox {
// The local encrypted archive task ledger is independent of execution and
// model state. Plaintext JSON is an opaque codec value at this boundary.
enum class Code { ok, missing, invalid, io, busy, authentication, limit, unavailable };
enum class Extent { not_applied, committed, unknown };
struct Receipt {
  Code code{};
  Extent extent{};
  int system{}, cleanup{};
};
struct NameQuery {
  std::string root, name;
};
struct Inventory {
  Receipt receipt;
  std::vector<std::string> names;
};
struct Record {
  std::string name, plaintext;
};
struct ReadReceipt {
  Receipt receipt;
  std::vector<Record> records;
};
struct Write {
  std::string operation, plaintext;
  std::uint64_t timestamp{};
};
[[nodiscard]] Inventory inventory(std::string root) noexcept;
[[nodiscard]] Receipt exists(NameQuery value) noexcept;
[[nodiscard]] Receipt synchronize(std::string root) noexcept;
[[nodiscard]] Receipt retire(NameQuery value) noexcept;

class Owner {
  struct KeyState;
  const std::string root_;
  std::unique_ptr<KeyState> key_;
  Receipt status_;

public:
  Owner(std::string root, std::vector<unsigned char> master) noexcept;
  ~Owner();
  Owner(Owner const&) = delete;
  Owner& operator=(Owner const&) = delete;
  [[nodiscard]] Receipt status() const noexcept { return status_; }
  [[nodiscard]] ReadReceipt read(std::string name) const noexcept;
  [[nodiscard]] ReadReceipt read_all() const noexcept;
  [[nodiscard]] Receipt write(Write value) const noexcept;
};
}
