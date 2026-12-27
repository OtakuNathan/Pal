#include "../include/pal_native/transfer.hpp"
#include "package_completion.hpp"
namespace pal::native_v1::bootstrap::package_completion {
namespace {
std::optional<double> terminal(std::string job, ir::Json const* value) {
    if (!value || !pkg::job_id(job) || !value->is_object() || !value->contains("job_id") ||
        (*value)["job_id"] != job || !value->contains("status") ||
        ((*value)["status"] != "ready" && (*value)["status"] != "failed") ||
        !value->contains("finished_at") || !(*value)["finished_at"].is_number())
        return {};
    auto when = (*value)["finished_at"].get<double>();
    if (!std::isfinite(when) || when < 0)
        return {};
    return when;
}
}
std::optional<Stamp> status_stamp(std::string job, ir::Json const* payload) {
    if (!payload || !payload->is_object() || !payload->contains("jobs"))
        return {};
    auto const* jobs = &(*payload)["jobs"];
    if (!jobs->is_array() || jobs->size() != 1)
        return {};
    if (auto when = terminal(job, &(*jobs)[0]))
        return Stamp{transfer::move(job), *when};
    return {};
}
Result render(pkg::job::Notify notice, Origin origin) {
    if (origin.turn.empty() || origin.route.scope.empty())
        return pkg::Failure{"missing package completion binding"};
    auto stamp = terminal(notice.id, &notice.record);
    if (!stamp || ir::validate_wire_json(&notice.record))
        return pkg::Failure{"invalid package completion record"};
    for (auto key : {"notification", "notification_error", "next_step"})
        notice.record.erase(key);
    auto projected = pkg::project_record(std::exchange(notice.record, {}));
    if (std::holds_alternative<pkg::Failure>(projected))
        return std::get<pkg::Failure>(transfer::move(projected));
    nlohmann::json sorted = std::get<ir::Json>(transfer::move(projected));
    ir::Message message;
    message.message_id.assign("package:" + notice.id + ":completed");
    message.semantic_kind.assign("runtime_context_artifact");
    message.parts.emplace_back(ir::Text{
        "<runtime_context_update>Background package operation completed. This is an observation, "
        "not a new user request. Continue unfinished work from the initiating task within its existing "
        "authorization. Do not repeat the operation. Inspect the actual activation result; "
        "completion alone does not mean activation succeeded.</runtime_context_update>\n" +
        sorted.dump()});
    auto finished = *stamp;
    return Observation{
        {transfer::move(notice).id, finished}, transfer::move(origin), transfer::move(message)};
}
std::optional<pkg::Failure> Queue::enqueue(pkg::job::Notify notice, Origin origin) {
    auto value = render(transfer::move(notice), transfer::move(origin));
    if (std::holds_alternative<pkg::Failure>(value))
        return std::get<pkg::Failure>(transfer::move(value));
    auto item = std::get<Observation>(transfer::move(value));
    if (early_.contains({item.stamp.job, item.stamp.finished, item.origin.route.scope}))
        return {};
    for (auto it = pending_.begin(); it != pending_.end(); ++it)
        if (it->stamp.job == item.stamp.job)
            return pkg::Failure{"duplicate package completion"};
    pending_.push_back(transfer::move(item));
    return {};
}
void Queue::delivered(Stamp stamp, std::string scope, bool producer_active) {
    if (scope.empty() || !std::isfinite(stamp.finished) || !pkg::job_id(stamp.job))
        return;
    auto it = pending_.begin();
    while (it != pending_.end() &&
           !(it->stamp.matches(stamp.job, stamp.finished) && it->origin.route.scope == scope))
        ++it;
    if (it != pending_.end())
        pending_.erase(it);
    else if (producer_active)
        early_.emplace(std::exchange(stamp.job, {}), stamp.finished, transfer::move(scope));
}
std::optional<Stamp> Queue::next() const {
    if (pending_.empty())
        return {};
    return pending_.front().stamp;
}
std::optional<Observation> Queue::claim(Stamp stamp) {
    if (pending_.empty() || !pending_.front().stamp.matches(stamp.job, stamp.finished))
        return {};
    auto value = std::exchange(pending_.front(), {});
    pending_.pop_front();
    return value;
}
}
