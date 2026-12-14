#pragma once
#include "snapshot_cleanup_receipt.hpp"
#include "snapshot_cleanup_value.hpp"
#include "snapshot_retirement_io.hpp"

namespace pal::native_v1::persistence {
// This transaction runs on the storage owner under the existing journal's
// exclusive directory fence. The head contains either the entire original
// debt or the entire acknowledgement. A failed/unknown publication never
// authorizes a live graph replacement; authenticate the head before replay.
// No full L1 reconstruction or history cursor change is needed.
template <class Sync>
snapshot_retirement::Settlement
JournalOwner<Sync>::settle_snapshot_retirements(std::uint64_t sequence,
                                                snapshot_retirement::Plan plan) {
    using namespace snapshot_retirement;
    Settlement result;
    result.requested = plan.count();
    auto reject = [&](Failure failure) {
        result.journal = reply(failure);
        return result;
    };
    if (read_only_ || phase_.state() != JournalMachine::State::Ready || !cursor_ || !sequence ||
        cursor_->sequence != sequence)
        return reject({Code::stale});
    if (!result.requested || cursor_->sequence == std::numeric_limits<std::uint64_t>::max())
        return reject({Code::invalid});
    bool rebase = false;
    auto directory = save_directory(rebase);
    if (!directory.failure.ok())
        return reject(directory.failure);
    if (rebase || !cursor_ || cursor_->sequence != sequence)
        return reject({Code::stale});
    auto modules = indexed_.find("modules");
    if (modules == indexed_.end() || !modules->is_object())
        return reject({Code::invalid});
    auto execution = modules->find("execution");
    if (execution == modules->end() || !execution->is_object() ||
        !execution->contains("schema_version") || (*execution)["schema_version"] != "2" ||
        !execution->contains("payload"))
        return reject({Code::invalid});
    auto prepared = snapshot_retirement::prepare((*execution)["payload"], std::move(plan));
    if (!prepared.failure.ok())
        return reject(prepared.failure);
    // Encode the one exact durable change before any unlink.
    auto operations = Json::array(
        {Json::array({static_cast<unsigned>(DeltaKind::set),
                      Json::array({"modules", "execution", "payload", "result_snapshots"}),
                      prepared.value.snapshots})});
    auto encoded = encode_value(operations);
    if (!encoded.failure.ok())
        return reject(encoded.failure);
    for (auto& ref : prepared.value.retired) {
        auto physical = snapshot_retirement::retire(
            root_, {std::move(ref.snapshot_id), std::move(ref.path), std::move(ref.digest),
                    ref.size_bytes, std::move(ref.origin_call_id), std::move(ref.coverage)});
        if (!physical.failure.ok()) {
            result.physical_failure = physical.failure;
            return reject({Code::io, physical.failure.system_error, Extent::not_applied,
                           physical.failure.cleanup_error});
        }
        ++result.confirmed;
    }
    result.journal = commit_record(directory.value.get(), std::move(encoded.value), false, [&] {
        (*execution)["payload"]["result_snapshots"] = std::move(prepared.value.snapshots);
    });
    return result;
}
}
