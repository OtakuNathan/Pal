#pragma once
#include <cstdint>
#include <string>
#include <memory>
namespace pal::native_v1::dreaming {
enum class Action : std::uint32_t {
  validate = 1,
  classify = 2,
  seed = 3,
  tree = 4,
  enrich = 5,
  writes = 6,
  lookup = 7,
  save = 8,
  discover = 9,
  scheduled = 10,
  record = 11,
  reject = 12,
  index = 13,
  merge = 14,
  snapshot = 15,
  enqueue = 16,
  verify = 17,
  policy = 18,
  fits = 19,
  batch = 20,
  review = 21,
  plan = 22,
  reserve = 23,
  evidence = 24,
  preview = 25,
  source_guard = 26,
  revision_terms = 27,
  flush_revisions = 28,
  preview_candidate = 29
};
enum class Status : std::uint32_t { ok, invalid, unavailable };
struct Receipt {
  Status status;
  std::string text;
};
class BatchPlan {
public:
  virtual Receipt resume(std::string) noexcept = 0;
  virtual ~BatchPlan() = default;
};
struct Contract {
  std::uint32_t version, size;
  Receipt (*invoke)(Action, std::string) noexcept;
  std::unique_ptr<BatchPlan> (*plan)() noexcept;
};
using Entry = const Contract* (*)() noexcept;
}
