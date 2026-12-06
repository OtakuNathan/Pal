#pragma once
#include "lifecycle_lane.hpp"
#include <Python.h>
namespace portal::pal_live {
struct GateWithoutGil {
    PyThreadState* state = PyEval_SaveThread();
    GateWithoutGil() = default;
    GateWithoutGil(GateWithoutGil const&) = delete;
    ~GateWithoutGil() {
        PyEval_RestoreThread(state);
    }
};
namespace logical = ::pal::native_v1::execution::logical;
namespace snapshots = ::pal::native_v1::execution::snapshots;
class ExecutionGate {
    ::pal::native_v1::execution::GateLane lane_;
    using Ticket = ::pal::native_v1::execution::GateTicketNumber;
    using Mount = ::pal::native_v1::execution::MountNumber;
    using Update = ::pal::native_v1::execution::RegistryUpdate;
    using Worker = ::pal::native_v1::execution::WorkerNumber;
    using Observation = ::pal::native_v1::execution::WorkerObservation;

  public:
    explicit ExecutionGate(::pal::native_v1::execution::GateConfiguration config)
        : lane_(config.capacity, config.worker_capacity) {}
    int status() const noexcept {
        return static_cast<int>(lane_.status());
    }

    logical::Receipt<logical::StoreNumber> logical_create() noexcept {
        GateWithoutGil unlock;
        return lane_.logical_create();
    }
    logical::Status logical_retire(logical::StoreNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_retire(id);
    }
    logical::Receipt<logical::Context> logical_begin(logical::StoreNumber id,
                                                     logical::Begin request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::Context>>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.begin(request);
            });
    }
    logical::Receipt<logical::Context> logical_context(logical::StoreNumber id,
                                                       std::string session) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::Context>>(
            id, [session = std::move(session)](logical::Store& s) noexcept {
                return s.context(session);
            });
    }
    logical::Receipt<logical::Context> logical_begin_turn(logical::StoreNumber id,
                                                          logical::BeginTurn request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::Context>>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.begin_turn(request);
            });
    }
    logical::Receipt<logical::Context> logical_turn_context(logical::StoreNumber id,
                                                            logical::TurnQuery request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::Context>>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.context_for_turn(request);
            });
    }
    logical::Status logical_forget_turn(logical::StoreNumber id, std::string turn) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id,
            [turn = std::move(turn)](logical::Store& s) noexcept { return s.forget_turn(turn); });
    }
    logical::Status logical_set_visible(logical::StoreNumber id,
                                        logical::VisibleResults request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [request = std::move(request)](logical::Store& s) mutable noexcept {
                return s.set_visible(std::move(request));
            });
    }
    logical::Receipt<std::optional<std::vector<std::string>>>
    logical_visible(logical::StoreNumber id, std::string turn) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_read<logical::Receipt<std::optional<std::vector<std::string>>>>(
            id,
            [turn = std::move(turn)](logical::Store const& s) noexcept { return s.visible(turn); });
    }
    logical::Status logical_clear_visible(logical::StoreNumber id, std::string turn) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id,
            [turn = std::move(turn)](logical::Store& s) noexcept { return s.clear_visible(turn); });
    }
    logical::Receipt<logical::StateBundle> logical_bundle(logical::StoreNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_read<logical::Receipt<logical::StateBundle>>(
            id, [](logical::Store const& s) noexcept { return s.bundle(); });
    }
    logical::Receipt<logical::Context> logical_record(logical::StoreNumber id,
                                                      logical::DeliveryRequest request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::Context>>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.record(request);
            });
    }
    logical::Receipt<std::optional<logical::Grant>>
    logical_grant(logical::StoreNumber id, logical::GrantQuery query) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_read<logical::Receipt<std::optional<logical::Grant>>>(
            id, [query = std::move(query)](logical::Store const& s) noexcept {
                return s.file_grant(query);
            });
    }
    logical::Receipt<std::optional<logical::Snapshot>>
    logical_snapshot(logical::StoreNumber id, logical::FileQuery query) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_read<logical::Receipt<std::optional<logical::Snapshot>>>(
            id, [query = std::move(query)](logical::Store const& s) noexcept {
                return s.file_snapshot(query);
            });
    }
    logical::Status logical_set_snapshot(logical::StoreNumber id,
                                         logical::SnapshotRequest request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.set_snapshot(request);
            });
    }
    logical::Status logical_invalidate(logical::StoreNumber id, logical::FileKey request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.invalidate(request);
            });
    }
    logical::Status logical_retire_session(logical::StoreNumber id, std::string session) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [session = std::move(session)](logical::Store& s) noexcept {
                return s.retire_session(session);
            });
    }
    logical::Receipt<std::vector<std::string>>
    logical_retire_results(logical::StoreNumber id, logical::RetireResults request) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<std::vector<std::string>>>(
            id, [request = std::move(request)](logical::Store& s) noexcept {
                return s.retire_results(request);
            });
    }
    logical::Receipt<logical::StateData> logical_state(logical::StoreNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_read<logical::Receipt<logical::StateData>>(
            id, [](logical::Store const& s) noexcept { return s.snapshot(); });
    }
    logical::Receipt<logical::CandidateNumber> logical_prepare(logical::StoreNumber id,
                                                               logical::StateBundle data) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Receipt<logical::CandidateNumber>>(
            id, [data = std::move(data)](logical::Store& s) mutable noexcept {
                return s.prepare(std::move(data));
            });
    }
    logical::Status logical_install(logical::StoreNumber id,
                                    logical::CandidateNumber candidate) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [candidate](logical::Store& s) noexcept { return s.install(candidate); });
    }
    logical::Status logical_discard(logical::StoreNumber id,
                                    logical::CandidateNumber candidate) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [candidate](logical::Store& s) noexcept { return s.discard_prepared(candidate); });
    }
    logical::Status logical_reset(logical::StoreNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.logical_call<logical::Status>(
            id, [](logical::Store& s) noexcept { return s.reset(); });
    }
    snapshots::Receipt<snapshots::LedgerNumber> result_snapshot_create(std::string root) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_create(std::move(root));
    }
    snapshots::Status result_snapshot_retire(snapshots::LedgerNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_retire(id);
    }
    snapshots::files::CaptureReply
    result_snapshot_capture_begin(snapshots::LedgerNumber id,
                                  snapshots::files::CaptureRequest request) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_capture_begin(id, std::move(request));
    }
    snapshots::files::CaptureReply
    result_snapshot_capture_apply(snapshots::files::CaptureNumber id,
                                  snapshots::files::CaptureCommand request) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_capture_apply(id, std::move(request));
    }
    snapshots::files::ReapReply result_snapshot_reap(snapshots::LedgerNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_reap(id);
    }
    snapshots::files::SweepReply result_snapshot_sweep(snapshots::LedgerNumber id) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_sweep(id);
    }
    snapshots::files::PreviewReply
    result_snapshot_preview(snapshots::LedgerNumber id,
                            snapshots::files::PreviewRequest request) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_preview(id, std::move(request));
    }
    snapshots::Response result_snapshot_apply(snapshots::LedgerNumber id,
                                              snapshots::Command request) noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot_apply(id, std::move(request));
    }
    ::pal::native_v1::execution::GateSubmission submit(int mode, int fd) {
        return lane_.submit(static_cast<::pal::native_v1::execution::GateMode>(mode), fd);
    }
    ::pal::native_v1::execution::GateSubmission submit_bound(int mode, int fd, Mount mount) {
        if (!mount.value)
            return {::pal::native_v1::execution::GateCode::wrong_mount, {}};
        return lane_.submit(static_cast<::pal::native_v1::execution::GateMode>(mode), fd, mount);
    }
    ::pal::native_v1::execution::MountReceipt prepare_mount() noexcept {
        GateWithoutGil unlock;
        return lane_.prepare_mount();
    }
    ::pal::native_v1::execution::RegistryReceipt publish_registry(Update update) noexcept {
        GateWithoutGil unlock;
        return lane_.publish(std::move(update));
    }
    ::pal::native_v1::execution::RegistryReceipt registry_snapshot() noexcept {
        GateWithoutGil unlock;
        return lane_.registry_snapshot();
    }
    int admit_mount(Mount mount) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.admit_mount(mount));
    }
    int activate_private(Mount mount) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.activate_private(mount));
    }
    int revoke_mount(Mount mount) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.revoke_mount(mount));
    }
    ::pal::native_v1::execution::WorkerOffer prepare_worker(Ticket parent) noexcept {
        GateWithoutGil unlock;
        return lane_.prepare_worker(parent);
    }
    int claim_worker(Worker worker) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.claim_worker(worker));
    }
    int cancel_worker(Worker worker) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.cancel_worker(worker));
    }
    ::pal::native_v1::execution::WorkerSettlement settle_worker(Worker worker,
                                                                Observation observation) noexcept {
        GateWithoutGil unlock;
        return lane_.settle_worker(worker, observation);
    }
    int release(Ticket ticket) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.release(ticket));
    }
    int abandon(Ticket ticket) noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.abandon(ticket));
    }
    ::pal::native_v1::execution::GateSnapshot snapshot() noexcept {
        GateWithoutGil unlock;
        return lane_.snapshot();
    }
    int close() noexcept {
        GateWithoutGil unlock;
        return static_cast<int>(lane_.close());
    }
};
}
