#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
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
struct Stored {
    std::string id;
    unsigned revision;
    Publication publication;
    std::optional<Failure> error{};
};
struct Write {
    std::string id;
    unsigned revision;
    std::string previous, content;
    [[nodiscard]] Stored failed(std::string diagnostic, int system, Publication visibility) const {
        return {id, revision, visibility, Failure{transfer::move(diagnostic), system}};
    }
    [[nodiscard]] Stored failed(std::string diagnostic, int system) const {
        return failed(transfer::move(diagnostic), system, Publication::absent);
    }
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
        pending_.assign(record_.dump());
        return {Write{id_, ++revision_, committed_, pending_}};
    }
    Step terminal() {
        auto result = *std::exchange(joined_, std::nullopt);
        record_.erase("next_step");
        wire_json::put(&record_, "finished_at", result.finished);
        if (auto* failed = std::get_if<Failure>(&result.result)) {
            wire_json::put(&record_, "status", "failed");
            wire_json::put(&record_, "error", std::exchange(failed->diagnostic, {}));
            if (failed->system)
                wire_json::put(&record_, "system", failed->system);
        } else {
            wire_json::put(&record_, "status", "ready");
            wire_json::put(&record_, "result", std::get<Json>(transfer::move(result).result));
        }
        wire_json::put(&record_, "notification",
                       !background_ ? "not_needed"
                       : notify_    ? "pending"
                                    : "unavailable");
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
        id_.assign(std::exchange(request.id, {}));
        notify_ = request.notify;
        wait_ms_ = request.wait_ms;
        auto started = request.started;
        operation_.emplace(transfer::move(request).operation);
        auto name = std::holds_alternative<Install>(*operation_)   ? "install"
                    : std::holds_alternative<Prepare>(*operation_) ? "prepare"
                                                                   : "uninstall";
        wire_json::replace(
            &record_,
            {{"job_id", id_}, {"operation", name}, {"started_at", started}, {"status", "running"}});
        return write();
    }
    [[nodiscard]] Step elapsed(Elapsed receipt) {
        if (receipt.id != id_ || !advance(E::Timeout))
            return {Rejected::stale};
        background_ = true;
        wire_json::put(&record_, "notification", notify_ ? "scheduled" : "unavailable");
        wire_json::put(
            &record_, "next_step",
            notify_
                ? "Completion will be delivered to Pal to continue the initiating task when it is idle; do not poll or repeat the operation."
                : "No completion notice is available; use inspect_package_status with this job_id and a bounded wait_ms. Do not repeat the operation.");
        return write();
    }
    [[nodiscard]] Step completed(Completed receipt) {
        if (receipt.id != id_)
            return {Rejected::stale};
        if (!std::isfinite(receipt.finished) || receipt.finished < 0)
            return {Rejected::invalid};
        if (auto* result = std::get_if<Json>(&receipt.result);
            result && ir::validate_wire_json(&*result))
            return {Rejected::invalid};
        if (auto* failure = std::get_if<Failure>(&receipt.result);
            failure && (failure->diagnostic.empty() || !ir::valid_utf8(failure->diagnostic)))
            return {Rejected::invalid};
        if (!advance(E::Complete))
            return {Rejected::stale};
        joined_.emplace(transfer::move(receipt));
        if (phase_ == S::Joined)
            return {Pending{}};
        return terminal();
    }
    [[nodiscard]] Step delivered(Delivery receipt) {
        if (receipt.id != id_)
            return {Rejected::stale};
        if (receipt.error &&
            (receipt.error->diagnostic.empty() || !ir::valid_utf8(receipt.error->diagnostic)))
            return {Rejected::invalid};
        if (!advance(E::Receipt))
            return {Rejected::stale};
        wire_json::put(&record_, "notification", receipt.error ? "failed" : "queued");
        if (receipt.error)
            wire_json::put(&record_, "notification_error",
                           std::exchange(receipt.error->diagnostic, {}));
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
            committed_.assign(std::exchange(pending_, {}));
        else
            pending_.clear();
        // Capture the durable running image before terminal() changes it.
        std::optional<Json> handle;
        if (handoff && ok)
            handle.emplace(record_);
        auto action = [this, ok]() -> Action {
            if (phase_ == S::Executing)
                return Launch{id_, *std::exchange(operation_, std::nullopt), wait_ms_};
            if (phase_ == S::Saving)
                return terminal().action;
            if (phase_ == S::Notifying)
                return Notify{id_, record_};
            if (phase_ == S::Done && !ok)
                return Unconfirmed{};
            if (phase_ == S::Done)
                return Closed{std::exchange(record_, {})};
            return Pending{};
        };
        auto publication = receipt.publication;
        return {action(), transfer::move(handle), transfer::move(receipt).error, publication};
    }
};
}
