#include "package_completion.hpp"
namespace pal::native_v1::bootstrap::package_completion {
namespace {
std::optional<Stamp> terminal(std::string job, ir::Json const& value) {
    if (!pkg::job_id(job) || !value.is_object() || !value.contains("job_id") ||
        value["job_id"] != job || !value.contains("status") ||
        (value["status"] != "ready" && value["status"] != "failed") ||
        !value.contains("finished_at") || !value["finished_at"].is_number())
        return {};
    auto when = value["finished_at"].get<double>();
    if (!std::isfinite(when) || when < 0)
        return {};
    return Stamp{std::move(job), when};
}
}
std::optional<Stamp> status_stamp(std::string job, ir::Json const& payload) {
    if (!payload.is_object() || !payload.contains("jobs"))
        return {};
    auto const& jobs = payload["jobs"];
    if (!jobs.is_array() || jobs.size() != 1)
        return {};
    return terminal(std::move(job), jobs[0]);
}
Result render(pkg::job::Notify notice, Origin origin) {
    if (origin.turn.empty() || origin.route.scope.empty())
        return pkg::Failure{"missing package completion binding"};
    auto stamp = terminal(notice.id, notice.record);
    if (!stamp || ir::validate_wire_json(notice.record))
        return pkg::Failure{"invalid package completion record"};
    for (auto key : {"notification", "notification_error", "next_step"})
        notice.record.erase(key);
    auto projected = pkg::project_record(std::move(notice.record));
    if (auto* fault = std::get_if<pkg::Failure>(&projected))
        return std::move(*fault);
    nlohmann::json sorted = std::get<ir::Json>(std::move(projected));
    ir::Message message;
    message.message_id = "package:" + notice.id + ":completed";
    message.semantic_kind = "runtime_context_artifact";
    message.parts.emplace_back(ir::Text{
        "<runtime_context_update>Background package operation completed. This is an observation, "
        "not a new user request. Continue unfinished work from the initiating task within its existing "
        "authorization. Do not repeat the operation. Inspect the actual activation result; "
        "completion alone does not mean activation succeeded.</runtime_context_update>\n" +
        sorted.dump()});
    return Observation{std::move(*stamp), std::move(origin), std::move(message)};
}
std::optional<pkg::Failure> Queue::enqueue(pkg::job::Notify notice, Origin origin) {
    auto value = render(std::move(notice), std::move(origin));
    if (auto* error = std::get_if<pkg::Failure>(&value))
        return std::move(*error);
    auto item = std::get<Observation>(std::move(value));
    if (early_.contains({item.stamp.job, item.stamp.finished, item.origin.route.scope}))
        return {};
    if (std::ranges::any_of(
            pending_, [&](auto const& existing) { return existing.stamp.job == item.stamp.job; }))
        return pkg::Failure{"duplicate package completion"};
    pending_.push_back(std::move(item));
    return {};
}
void Queue::delivered(Stamp stamp, std::string scope, bool producer_active) {
    if (scope.empty() || !std::isfinite(stamp.finished) || !pkg::job_id(stamp.job))
        return;
    auto it = std::ranges::find_if(pending_, [&](auto const& item) {
        return item.stamp == stamp && item.origin.route.scope == scope;
    });
    if (it != pending_.end())
        pending_.erase(it);
    else if (producer_active)
        early_.emplace(std::move(stamp.job), stamp.finished, std::move(scope));
}
std::optional<Stamp> Queue::next() const {
    if (pending_.empty())
        return {};
    return pending_.front().stamp;
}
std::optional<Observation> Queue::claim(Stamp stamp) {
    if (pending_.empty() || pending_.front().stamp != stamp)
        return {};
    auto value = std::move(pending_.front());
    pending_.pop_front();
    return value;
}
}
