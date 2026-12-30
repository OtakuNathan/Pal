#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "memory_index_refresh.hpp"
#include "memory_swap_store.hpp"

namespace pal::native_v1::memory::swap_runner {
// Every step is an owning value transferred through the FF work receipt.
// No provider object lives in the resident's SQLite transaction. The slot
// owner decides when to dispatch the next batch or join and pause.
struct Batch {
    std::string root, id, generation, provider, row;
    swap::Json profile;
    port::Owner<index_refresh::Operation> facet;
};
enum class Code { batch, terminal, refused, failed, unconfirmed };
struct Result {
    Code code = Code::refused;
    std::string job{}, diagnostic{};
    std::optional<Batch> next{};
    swap::Receipt storage{};
    index_refresh::Code physical = index_refresh::Code::refused;
    swap::Extent launch = swap::Extent::not_applied;
    std::optional<swap::Receipt> recovery_error{};
};
namespace detail {
using swap::Json;
using Operation = swap::Operation;
inline swap::Receipt transact(std::string root, Operation operation, Json payload,
                              std::string stamp) {
    return swap::run(transfer::move(root), static_cast<unsigned>(operation), payload.dump(),
                     transfer::move(stamp), 0, 0);
}
inline std::optional<Json> one(swap::Receipt const* receipt) {
    if (receipt->stage != swap::Stage::complete || receipt->system || receipt->sqlite ||
        receipt->cleanup || receipt->extent == swap::Extent::unknown || receipt->jobs.size() != 1)
        return {};
    auto value = Json::parse(receipt->jobs.front(), nullptr, false);
    if (!value.is_object())
        return {};
    return value;
}
inline Result refused(swap::Receipt receipt, std::string message, index_refresh::Code physical) {
    return {receipt.extent == swap::Extent::unknown || physical == index_refresh::Code::unconfirmed
                ? Code::unconfirmed
                : Code::refused,
            {},
            transfer::move(message),
            {},
            transfer::move(receipt),
            physical};
}
inline Result refused(swap::Receipt receipt, std::string message) {
    return refused(transfer::move(receipt), transfer::move(message), index_refresh::Code::refused);
}

inline std::optional<Json> parse_profile(std::string text, bool describe) {
    auto value = Json::parse(text, nullptr, false);
    if (!value.is_object() || value.size() != (describe ? 1u : 5u) || !value.contains("profile") ||
        !swap::detail::valid_profile(&value["profile"]))
        return {};
    return value;
}
inline Result failed(Batch batch, std::string diagnostic, index_refresh::Code physical,
                     std::string stamp) {
    if (diagnostic.empty() || diagnostic.find('\0') != diagnostic.npos)
        diagnostic.assign("Memory index physical receipt unavailable");
    auto stored = transact(batch.root, Operation::failure_record,
                           {{"job_id", batch.id}, {"job_json", batch.row}, {"error", diagnostic}},
                           transfer::move(stamp));
    // Do not fabricate a failed/complete durable state after a failed write.
    auto observed = one(&stored);
    if (!observed)
        return refused(transfer::move(stored), transfer::move(diagnostic), physical);
    auto code = physical == index_refresh::Code::unconfirmed ? Code::unconfirmed : Code::failed;
    if ((*observed)["phase"] == "superseded")
        code = Code::terminal;
    auto row = stored.jobs.front();
    return {code, transfer::move(row),    transfer::move(diagnostic),
            {},   transfer::move(stored), physical};
}
inline Result accept(Batch batch, Json report, std::string stamp) {
    auto stored = transact(
        batch.root, Operation::index_step,
        {{"job_id", batch.id}, {"job_json", batch.row}, {"report", transfer::move(report)}}, stamp);
    auto value = one(&stored);
    if (!value)
        return refused(transfer::move(stored), "Native index continuation transaction refused",
                       index_refresh::Code::completed);
    auto row = swap::detail::string(&*value, "job_json"),
         action = swap::detail::string(&*value, "action"),
         generation = swap::detail::string(&*value, "generation"),
         provider = swap::detail::string(&*value, "provider"),
         error = swap::detail::string(&*value, "error");
    if (!row || !action || !generation || !provider || !error || *generation != batch.generation ||
        *provider != batch.provider)
        return refused(transfer::move(stored), "Native index continuation binding invalid",
                       index_refresh::Code::completed);
    batch.row.assign(*transfer::move(row));
    if (*action == "batch") {
        auto row = batch.row;
        return {Code::batch,           transfer::move(row),    {},
                transfer::move(batch), transfer::move(stored), index_refresh::Code::completed};
    }
    if (*action == "finish" || *action == "stop")
        return {Code::terminal,         std::exchange(batch.row, {}),  {}, {},
                transfer::move(stored), index_refresh::Code::completed};
    if (*action == "failure")
        return failed(transfer::move(batch), *transfer::move(error), index_refresh::Code::completed,
                      transfer::move(stamp));
    return refused(transfer::move(stored), "Native index continuation action invalid",
                   index_refresh::Code::completed);
}
}
// The currently mounted physical factory can only index its already
// committed generation. Prepublication migration requires a separate
// scoped source/target facet and cannot silently enter this runner.
inline Result start(std::string root, std::string id, std::string stamp,
                    port::Owner<index_refresh::Operation> facet, bool resume,
                    std::optional<swap::RecoverySelection> recovery) {
    using namespace detail;
    Json preparation{{"job_id", id}, {"resume", resume}};
    if (recovery) {
        if (resume || recovery->needs_source || recovery->id != id)
            return refused({}, "Native cold recovery selection identity invalid");
        wire_json::put(&preparation, "head", std::exchange(recovery->head, {}));
        wire_json::put(&preparation, "job_json", std::exchange(recovery->row, {}));
    }
    auto stored = transact(root, Operation::launch_prepare, transfer::move(preparation), stamp);
    auto plan = one(&stored);
    if (!plan)
        return refused(transfer::move(stored), "Native migration launch preparation refused");
    auto row = swap::detail::string(&*plan, "job_json"),
         action = swap::detail::string(&*plan, "action"),
         head = swap::detail::string(&*plan, "head");
    if (!row || !action || !head || !plan->contains("needs_source") ||
        !(*plan)["needs_source"].is_boolean())
        return refused(transfer::move(stored), "Native migration launch receipt invalid");
    if (*action == "ignore" || *action == "supersede")
        return {Code::terminal, std::exchange(*row, {}), {}, {}, transfer::move(stored)};
    if (*action != "run" || (*plan)["needs_source"].get<bool>() || !facet)
        return refused(transfer::move(stored),
                       "Native committed migration provider unavailable for this job");
    auto job = swap::detail::decode_job(*row);
    if (!job || job->candidate != *head ||
        facet->binding() != index_refresh::Binding{root, job->target_provider, *head})
        return refused(transfer::move(stored),
                       "Native committed migration provider binding unavailable");
    auto settle_refusal = [root, id, stamp, recovery = bool(recovery),
                           observed_head = std::string(*head),
                           observed_row = std::string(*row)](Result result) -> Result {
        if (recovery && result.storage.extent == swap::Extent::not_applied) {
            // The describe effect is read-only. Record its refusal against
            // the exact still-current recovery observation, without turning
            // the original launch/physical refusal into a success.
            result.recovery_error.emplace(transact(root, Operation::recovery_failure,
                                                   {{"job_id", id},
                                                    {"head", observed_head},
                                                    {"job_json", observed_row},
                                                    {"error", result.diagnostic}},
                                                   stamp));
        }
        return result;
    };
    auto observed = facet->invoke({job->target_provider, 0, true});
    auto identity = observed.code == index_refresh::Code::completed &&
                            observed.provider == job->target_provider && observed.diagnostic.empty()
                        ? parse_profile(std::exchange(observed.state, {}), true)
                        : std::optional<Json>{};
    if (!identity)
        return settle_refusal(refused(transfer::move(stored),
                                      observed.diagnostic.empty()
                                          ? "Memory index provider identity receipt malformed"
                                          : std::exchange(observed.diagnostic, {}),
                                      observed.code));
    auto claimed = transact(root, Operation::launch_claim,
                            {{"job_id", id},
                             {"resume", resume},
                             {"job_json", *row},
                             {"head", *head},
                             {"target_provider", job->target_provider},
                             {"profile", (*identity)["profile"]}},
                            stamp);
    auto receipt = one(&claimed);
    if (!receipt)
        return settle_refusal(refused(transfer::move(claimed),
                                      "Native migration launch claim refused", observed.code));
    auto launch_extent = claimed.extent;
    auto claimed_row = swap::detail::string(&*receipt, "job_json");
    if (!claimed_row || (*receipt)["head"] != *head || (*receipt)["action"] != "run" ||
        (*receipt)["needs_source"] != false)
        return refused(transfer::move(claimed), "Native migration launch claim binding changed",
                       observed.code);
    Batch batch{transfer::move(root),         transfer::move(id),
                *transfer::move(head),        std::exchange(job->target_provider, {}),
                *transfer::move(claimed_row), (*identity)["profile"],
                transfer::move(facet)};
    auto result = accept(transfer::move(batch), nullptr, transfer::move(stamp));
    result.launch = launch_extent;
    return result;
}
inline Result publish(Batch batch, index_refresh::Receipt physical, std::string stamp) {
    using namespace detail;
    auto value = physical.code == index_refresh::Code::completed &&
                         physical.provider == batch.provider && physical.diagnostic.empty()
                     ? parse_profile(std::exchange(physical.state, {}), false)
                     : std::optional<Json>{};
    if (!value || (*value)["profile"] != batch.profile) {
        auto kind = physical.code == index_refresh::Code::completed
                        ? index_refresh::Code::unconfirmed
                        : physical.code;
        return failed(transfer::move(batch),
                      physical.diagnostic.empty() ? "Memory index physical batch receipt invalid"
                                                  : std::exchange(physical.diagnostic, {}),
                      kind, transfer::move(stamp));
    }
    value->erase("profile");
    // The typed store checks the remaining counters and flags without a
    // default-on-malformed path. Reject before attempting any completion.
    if (!value->contains("pending") || !(*value)["pending"].is_number_unsigned() ||
        !value->contains("refreshed") || !(*value)["refreshed"].is_number_unsigned() ||
        !value->contains("read_only") || !(*value)["read_only"].is_boolean() ||
        !swap::detail::string(&*value, "error"))
        return failed(transfer::move(batch), "Memory index physical batch receipt invalid",
                      index_refresh::Code::unconfirmed, transfer::move(stamp));
    return accept(transfer::move(batch), *transfer::move(value), transfer::move(stamp));
}
inline Result next(Batch batch, std::string stamp, port::Owner<index_refresh::Dispatch>* dispatch) {
    auto admitted = detail::accept(transfer::move(batch), nullptr, stamp);
    if (!admitted.next)
        return admitted;
    auto* ready = &*admitted.next;
    index_refresh::Request request{ready->provider, 32, true};
    auto request_owner = ready->facet->detach(request);
    dispatch->reset(request_owner.release());
    if (*dispatch)
        return admitted;
    auto physical = ready->facet->invoke(transfer::move(request));
    return publish(*transfer::move(admitted).next, transfer::move(physical), transfer::move(stamp));
}
inline Result pause(Batch batch, std::string stamp) {
    // Only the enclosing FF owner can call after its exact batch joined.
    auto receipt = swap::run(batch.root, static_cast<unsigned>(swap::Operation::pause), batch.id,
                             transfer::move(stamp), 0, 0);
    if (!detail::one(&receipt))
        return detail::refused(transfer::move(receipt), "Native committed migration pause refused");
    auto row = receipt.jobs.front();
    return {Code::terminal, transfer::move(row), {}, {}, transfer::move(receipt)};
}
inline Result interrupt(Batch batch, std::string stamp) {
    return detail::failed(transfer::move(batch), "Migration interrupted; resume this job",
                          index_refresh::Code::refused, transfer::move(stamp));
}
}
