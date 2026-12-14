#pragma once
#include <cstdint>
#include <string>
#include <memory>
#include <variant>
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
    source_guard = 26,
    revision_terms = 27,
    flush_revisions = 28,
    preview_candidate = 29,
    pin_candidate = 30,
    catalogue = 31,
    frontier = 32,
    profile = 33,
    completion = 34,
    pending = 35,
    project_documents = 36,
    fingerprints = 37,
    project_clusters = 38,
    finish_review = 39
};
enum class Status : std::uint32_t { ok, invalid, unavailable, constraint };
struct Receipt {
    Status status;
    std::string text;
};
class BatchPlan {
  public:
    virtual Receipt resume(std::string) noexcept = 0;
    virtual ~BatchPlan() = default;
};
class CandidatePin {
  public:
    virtual Receipt close() noexcept = 0;
    virtual ~CandidatePin() = default;
};
using PinResult = std::variant<std::unique_ptr<CandidatePin>, Receipt>;
struct Contract {
    std::uint32_t version, size;
    Receipt (*invoke)(Action, std::string) noexcept;
    std::unique_ptr<BatchPlan> (*plan)() noexcept;
    PinResult (*pin)(std::string) noexcept;
};
using Entry = const Contract* (*)() noexcept;
}
