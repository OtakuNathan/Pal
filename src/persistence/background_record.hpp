#pragma once
#include "background_inbox.hpp"
#include <optional>
#include <string_view>

namespace pal::native_v1::background {
struct Record {
  std::string id, payload, delivery;
};
// A missing projection denotes a malformed row. An empty Item belongs to
// another route. Neither is eligible for checkpoint acknowledgement.
[[nodiscard]] std::optional<Item> project(Record record, std::string_view scope) noexcept;
}
