#pragma once
#include "package_inventory.hpp"
#include "pal_native/json_values.hpp"
#include <cmath>
#define SM_DEF "package_job_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::config::packages::job {
using Json = ir::Json;
using Phase = jacquard::PackageJobPhase;
using S = Phase::State;
using E = Phase::Event;
struct Install {
    std::string path;
};
struct Prepare {
    std::string name;
    Kind kind;
};
struct Uninstall {
    std::string name;
    bool purge_data;
};
using Operation = std::variant<Install, Prepare, Uninstall>;
struct Begin {
    std::string id;
    Operation operation;
    unsigned wait_ms;
    bool notify;
    double started;
};
enum class Publication { absent, uncertain, durable };
struct Write {
    std::string id;
    unsigned revision;
    std::string previous, content;
};
struct Stored {
    std::string id;
    unsigned revision;
    Publication publication;
    std::optional<Failure> error{};
};
[[nodiscard]] Stored persist(std::string root, Write request);
struct Launch {
    std::string id;
    Operation operation;
    unsigned wait_ms;
};
struct Notify {
    std::string id;
    Json record;
};
struct Elapsed {
    std::string id;
};
struct Completed {
    std::string id;
    Outcome result;
    double finished;
};
struct Delivery {
    std::string id;
    std::optional<Failure> error;
};
struct Unconfirmed {};
struct Closed {
    Json record;
};
struct Pending {};
enum class Rejected { invalid, stale };
using Action = std::variant<Rejected, Write, Launch, Notify, Closed, Unconfirmed, Pending>;
struct Step {
    Action action;
    // A durable running handle can be returned while the terminal write
    // is already due. No other receipt may publish the handle again.
    std::optional<Json> handle{};
    std::optional<Failure> storage_error{};
    Publication publication = Publication::absent;
};
class Owner final {
    S phase_ = S::Start;
    std::string id_, committed_, pending_;
    unsigned revision_{}, wait_ms_{};
    bool notify_{}, background_{};
    std::optional<Operation> operation_;
    Json record_;
    std::optional<Completed> joined_;
    bool advance(E event) {
        for (auto edge : Phase::Tab::kEdges)
            if (edge.from == phase_ && edge.event == event) {
                phase_ = edge.to;
                return true;
            }
        return false;
    }
    Step write() {
        pending_ = record_.dump();
        return {Write{id_, ++revision_, committed_, pending_}};
    }
    Step terminal() {
        auto result = std::move(*joined_);
        joined_.reset();
        record_.erase("next_step");
        record_["finished_at"] = result.finished;
        if (auto* failed = std::get_if<Failure>(&result.result)) {
            record_["status"] = "failed";
            record_["error"] = std::move(failed->diagnostic);
            if (failed->system)
                record_["system"] = failed->system;
        } else {
            record_["status"] = "ready";
            record_["result"] = std::get<Json>(std::move(result.result));
        }
        record_["notification"] = !background_ ? "not_needed" : notify_ ? "pending" : "unavailable";
        return write();
    }

  public:
    Owner() = default;
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    [[nodiscard]] bool executing() const noexcept {
        return phase_ == S::Executing;
    }
    [[nodiscard]] bool active() const noexcept {
        return phase_ != S::Start && phase_ != S::Done;
    }
    [[nodiscard]] Step begin(Begin request) {
        if (!job_id(request.id) || !std::isfinite(request.started) || request.started < 0 ||
            request.wait_ms > 5000)
            return {Rejected::invalid};
        if (!advance(E::Open))
            return {Rejected::stale};
        id_ = std::move(request.id);
        operation_.emplace(std::move(request.operation));
        notify_ = request.notify;
        wait_ms_ = request.wait_ms;
        auto name = std::holds_alternative<Install>(*operation_)   ? "install"
                    : std::holds_alternative<Prepare>(*operation_) ? "prepare"
                                                                   : "uninstall";
        record_ = {{"job_id", id_},
                   {"operation", name},
                   {"started_at", request.started},
                   {"status", "running"}};
        return write();
    }
    [[nodiscard]] Step elapsed(Elapsed receipt) {
        if (receipt.id != id_ || !advance(E::Timeout))
            return {Rejected::stale};
        background_ = true;
        record_["notification"] = notify_ ? "scheduled" : "unavailable";
        record_["next_step"] =
            notify_
                ? "Completion will be delivered to Pal to continue the initiating task when it is idle; do not poll or repeat the operation."
                : "No completion notice is available; use inspect_package_status with this job_id and a bounded wait_ms. Do not repeat the operation.";
        return write();
    }
    [[nodiscard]] Step completed(Completed receipt) {
        if (receipt.id != id_)
            return {Rejected::stale};
        if (!std::isfinite(receipt.finished) || receipt.finished < 0)
            return {Rejected::invalid};
        if (auto* result = std::get_if<Json>(&receipt.result);
            result && ir::validate_wire_json(*result))
            return {Rejected::invalid};
        if (auto* failure = std::get_if<Failure>(&receipt.result);
            failure &&
            (failure->diagnostic.empty() || ir::validate_wire_json(Json(failure->diagnostic))))
            return {Rejected::invalid};
        if (!advance(E::Complete))
            return {Rejected::stale};
        joined_.emplace(std::move(receipt));
        if (phase_ == S::Joined)
            return {Pending{}};
        return terminal();
    }
    [[nodiscard]] Step delivered(Delivery receipt) {
        if (receipt.id != id_)
            return {Rejected::stale};
        if (receipt.error && (receipt.error->diagnostic.empty() ||
                              ir::validate_wire_json(Json(receipt.error->diagnostic))))
            return {Rejected::invalid};
        if (!advance(E::Receipt))
            return {Rejected::stale};
        record_["notification"] = receipt.error ? "failed" : "queued";
        if (receipt.error)
            record_["notification_error"] = std::move(receipt.error->diagnostic);
        return write();
    }
    [[nodiscard]] Step stored(Stored receipt) {
        if (receipt.id != id_ || pending_.empty() || receipt.revision != revision_)
            return {Rejected::stale};
        const bool ok = receipt.publication == Publication::durable;
        if (ok == receipt.error.has_value())
            return {Rejected::invalid};
        const bool handoff = phase_ == S::Handoff || phase_ == S::Joined;
        E event = !ok                                             ? E::Fail
                  : phase_ == S::Opening                          ? E::Launch
                  : handoff                                       ? E::Published
                  : phase_ == S::Saving && background_ && notify_ ? E::Notify
                                                                  : E::Finish;
        if (!advance(event))
            return {Rejected::stale};
        if (receipt.publication != Publication::absent)
            committed_ = std::move(pending_);
        pending_.clear();
        Step step{Pending{}};
        if (handoff && ok)
            step.handle = record_;
        if (phase_ == S::Executing) {
            step.action = Launch{id_, std::move(*operation_), wait_ms_};
            operation_.reset();
        } else if (phase_ == S::Saving)
            step.action = terminal().action;
        else if (phase_ == S::Notifying)
            step.action = Notify{id_, record_};
        else if (phase_ == S::Done && !ok)
            step.action = Unconfirmed{};
        else if (phase_ == S::Done)
            step.action = Closed{std::move(record_)};
        step.publication = receipt.publication;
        step.storage_error = std::move(receipt.error);
        return step;
    }
};
}
