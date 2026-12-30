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
    const auto requested = plan.count();
    std::size_t confirmed{};
    auto reject = [this, requested](Failure failure) {
        return Settlement{reply(failure), {}, 0, requested};
    };
    if (read_only_ || phase_.state() != JournalMachine::State::Ready || !cursor_ || !sequence ||
        cursor_->sequence != sequence)
        return reject({Code::stale});
    if (!requested || cursor_->sequence == std::numeric_limits<std::uint64_t>::max())
        return reject({Code::invalid});
    bool rebase = false;
    auto directory = save_directory(&rebase);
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
    auto prepared = snapshot_retirement::prepare((*execution)["payload"], transfer::move(plan));
    if (!prepared.failure.ok())
        return reject(prepared.failure);
    // Encode the one exact durable change before any unlink.
    auto operations = Json::array(
        {Json::array({static_cast<unsigned>(DeltaKind::set),
                      Json::array({"modules", "execution", "payload", "result_snapshots"}),
                      prepared.value.snapshots})});
    auto encoded = encode_snapshot(&operations);
    if (!encoded.failure.ok())
        return reject(encoded.failure);
    for (auto ref : transfer::Drain{std::exchange(prepared.value.retired, {})}) {
        auto physical = snapshot_retirement::retire(
            root_, {std::exchange(ref.snapshot_id, {}), std::exchange(ref.path, {}),
                    std::exchange(ref.digest, {}), ref.size_bytes,
                    std::exchange(ref.origin_call_id, {}), std::exchange(ref.coverage, {})});
        if (!physical.failure.ok()) {
            return {reply({Code::io, physical.failure.system_error, Extent::not_applied,
                           physical.failure.cleanup_error}),
                    physical.failure, confirmed, requested};
        }
        ++confirmed;
    }
    auto publication = commit_record(directory.value.get(), transfer::move(encoded).value, false);
    if (publication.applied)
        (*execution)["payload"]["result_snapshots"].swap(prepared.value.snapshots);
    return {reply(publication.failure, publication.applied, publication.bytes, {}),
            {},
            confirmed,
            requested};
}
}
