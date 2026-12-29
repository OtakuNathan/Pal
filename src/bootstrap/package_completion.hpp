#pragma once
#include "../config/package_job.hpp"
#include "../channel/user_route.hpp"
#include <deque>
#include <set>
#include <tuple>
namespace pal::native_v1::bootstrap::package_completion {
namespace pkg = config::packages;
struct Stamp {
    std::string job;
    double finished{};
    bool operator==(Stamp other) const noexcept {
        return matches(other.job, other.finished);
    }
    [[nodiscard]] bool matches(std::string_view id, double at) const noexcept {
        return job == id && finished == at;
    }
};
struct Origin {
    std::string turn;
    channel::UserRoute route;
};
struct Observation {
    Stamp stamp;
    Origin origin;
    ir::Message message;
};
using Result = std::variant<Observation, pkg::Failure>;
[[nodiscard]] Result render(pkg::job::Notify notice, Origin origin);
// Only a successful exact-ID query may propose a consumption receipt.
[[nodiscard]] std::optional<Stamp> status_stamp(std::string job, ir::Json const* payload);
// Owner-loop storage. Claim only on admission. A refused background offer
// leaves the source record untouched. The opening route never enters IR.
class Queue {
    std::deque<Observation> pending_;
    // Status can commit between terminal journal publication and its FF
    // receipt. Only the running producer can still publish such a notice.
    std::set<std::tuple<std::string, double, std::string>> early_;

  public:
    [[nodiscard]] std::optional<pkg::Failure> enqueue(pkg::job::Notify notice, Origin origin);
    void delivered(Stamp stamp, std::string scope, bool producer_active);
    void producer_finished() {
        early_.clear();
    }
    [[nodiscard]] std::optional<Stamp> next() const;
    [[nodiscard]] std::optional<Observation> claim(Stamp stamp);
};
}
