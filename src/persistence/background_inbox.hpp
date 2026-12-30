#pragma once
#include <string>
#include <vector>

namespace pal::native_v1::background {
struct Item {
  std::string id, text;
};
struct Status {
  int sqlite = 0, system = 0, cleanup = 0;
  [[nodiscard]] bool ok() const noexcept { return !sqlite && !system && !cleanup; }
};
struct Pending {
  Status status;
  std::vector<Item> items;
};
struct Acknowledgement {
  Status status;
  std::vector<std::string> ids;
};
// Route key stays outside the prompt. An existing handoff references a
// result already owned by the durable task inbox.
struct Confirmed {
  std::string scope;
  Item data;
  bool existing{};
};
[[nodiscard]] Pending confirm(std::string root, Confirmed notice) noexcept;
// Worker operations. Receipt identity comes from the column, never the payload.
[[nodiscard]] Pending read(std::string root, std::string scope) noexcept;
[[nodiscard]] Acknowledgement acknowledge(std::string root, std::vector<std::string> checkpointed) noexcept;
}
