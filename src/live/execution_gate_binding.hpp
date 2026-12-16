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
namespace file_registry = ::pal::native_v1::execution::file_registry;
namespace file_commit = ::pal::native_v1::execution::file_commit;
namespace file_io = ::pal::native_v1::execution::file_io;
namespace file_read = ::pal::native_v1::execution::file_read;
namespace file_mutation = ::pal::native_v1::execution::file_mutation;
namespace file_text = ::pal::native_v1::execution::file_text;
namespace file_execution = ::pal::native_v1::execution::file_execution;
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
    ~ExecutionGate() {
        GateWithoutGil unlock;
        (void)lane_.retire();
    }
    int status() const noexcept {
        return static_cast<int>(lane_.status());
    }

    using LogicalWithoutGil = GateWithoutGil;
#include "execution_logical_methods.inc"
#include "execution_file_registry_methods.inc"
#include "execution_file_async_methods.inc"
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
