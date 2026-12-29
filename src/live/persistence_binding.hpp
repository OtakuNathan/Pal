#pragma once
#include "../persistence/lane.hpp"
#include "../persistence/runtime_key.hpp"
#include <Python.h>
namespace portal::pal_live {
using ::pal::native_v1::persistence::read_checkpoint_payload;
class ResidentJournal {
    using Lane = ::pal::native_v1::persistence::Lane;
    using Packed = ::pal::native_v1::persistence::PackedValue;
    using HistoryPacked = ::pal::native_v1::persistence::HistoryPackedValue;
    using HistoryShell = ::pal::native_v1::persistence::HistoryShellValue;
    using Reply = ::pal::native_v1::persistence::Reply;
    using Code = ::pal::native_v1::persistence::Code;
    using Admission = ::pal::native_v1::persistence::Admission;
    using Taken = ::pal::native_v1::persistence::Taken;
    using Number = ::pal::native_v1::persistence::JournalNumber;
    struct Unlock {
        PyThreadState* state = PyEval_SaveThread();
        ~Unlock() {
            PyEval_RestoreThread(state);
        }
    };
    std::unique_ptr<Lane> lane_;
    ::pal::native_v1::persistence::Failure initial_failure_{Code::invalid};

  public:
    ResidentJournal(std::string root, bool read_only)
        : ResidentJournal(std::move(root), read_only, false) {}

  protected:
    ResidentJournal(std::string root, bool read_only, bool async_mode) {
        using namespace ::pal::native_v1::persistence;
        Unlock unlock;
        auto key = runtime_key::resolve(root, read_only ? runtime_key::Policy::inspect_empty_journal
                                                        : runtime_key::Policy::create_if_pristine);
        if (!key.failure.ok()) {
            initial_failure_ = key.failure;
            return;
        }
        if (!key.key && !read_only) {
            initial_failure_ = {Code::authentication};
            return;
        }
        // An explicitly empty inspection is never allowed to authenticate
        // later persisted state and cannot write. No key file is created.
        lane_ = std::make_unique<Lane>(std::move(root), key.key ? std::move(*key.key) : Key(Hash{}),
                                       read_only, async_mode);
    }

  public:
    Reply status() const noexcept {
        return {lane_ ? lane_->status() : initial_failure_};
    }
    Reply read() noexcept {
        Unlock unlock;
        return lane_ ? lane_->read() : Reply{initial_failure_};
    }
    Reply read_recovery() noexcept {
        Unlock unlock;
        return lane_
                   ? lane_->read(::pal::native_v1::persistence::SnapshotReadView::resident_recovery)
                   : Reply{initial_failure_};
    }
    Reply reset(Packed value) noexcept {
        Unlock unlock;
        return lane_ ? lane_->reset(std::move(value)) : Reply{initial_failure_};
    }
    Reply save_history(HistoryShell shell, HistoryPacked history, bool rebase) noexcept {
        Unlock unlock;
        return lane_ ? lane_->save_history(std::move(shell), std::move(history.packed), rebase)
                     : Reply{initial_failure_};
    }
    Reply
    save_history_metadata(HistoryShell shell, HistoryPacked history,
                          ::pal::native_v1::persistence::memory_metadata::StorageValue metadata,
                          bool rebase) noexcept {
        Unlock unlock;
        return lane_ ? lane_->save_history_metadata(std::move(shell), std::move(history.packed),
                                                    std::move(metadata.value), rebase)
                     : Reply{initial_failure_};
    }
    int wake_fd() const noexcept {
        return lane_ ? lane_->wake_fd() : -1;
    }
    Admission submit_read() noexcept {
        return lane_ ? lane_->submit_read() : Admission{initial_failure_};
    }
    Admission submit_read_recovery() noexcept {
        return lane_ ? lane_->submit_read(
                           ::pal::native_v1::persistence::SnapshotReadView::resident_recovery)
                     : Admission{initial_failure_};
    }
    Admission submit_save(Packed value, bool rebase) noexcept {
        return lane_ ? lane_->submit_save(std::move(value), rebase) : Admission{initial_failure_};
    }
    Admission submit_history(HistoryShell shell, HistoryPacked history, bool rebase) noexcept {
        return lane_ ? lane_->submit_history(std::move(shell), std::move(history.packed), rebase)
                     : Admission{initial_failure_};
    }
    Admission
    submit_history_metadata(HistoryShell shell, HistoryPacked history,
                            ::pal::native_v1::persistence::memory_metadata::StorageValue metadata,
                            bool rebase) noexcept {
        return lane_ ? lane_->submit_history_metadata(std::move(shell), std::move(history.packed),
                                                      std::move(metadata.value), rebase, nullptr)
                     : Admission{initial_failure_};
    }
    Admission submit_reset(Packed value) noexcept {
        return lane_ ? lane_->submit_reset(std::move(value)) : Admission{initial_failure_};
    }
    Taken take(Number ticket) noexcept {
        // The exceptional broken-descriptor path may have to join one exact
        // physical operation. Never hold the interpreter in that cold path.
        Unlock unlock;
        return lane_ ? lane_->take(ticket) : Taken{initial_failure_};
    }
    int archive_wake_fd() const noexcept {
        return lane_ ? lane_->archive_wake_fd() : -1;
    }
    Admission
    submit_archive(::pal::native_v1::persistence::archive_outbox::ReconcileQuery query) noexcept {
        return lane_ ? lane_->submit_archive(std::move(query)) : Admission{initial_failure_};
    }
    Admission
    submit_archive_stage(::pal::native_v1::persistence::archive_outbox::Stage query) noexcept {
        return lane_ ? lane_->submit_archive_stage(std::move(query)) : Admission{initial_failure_};
    }
    Admission submit_archive_prepared(
        ::pal::native_v1::persistence::archive_outbox::PreparedStage query) noexcept {
        return lane_ ? lane_->submit_archive_prepared(std::move(query))
                     : Admission{initial_failure_};
    }
    Admission submit_archive_target(
        ::pal::native_v1::persistence::archive_outbox::ResetTarget query) noexcept {
        return lane_ ? lane_->submit_archive_target(std::move(query)) : Admission{initial_failure_};
    }
    Admission submit_archive_inventory() noexcept {
        return lane_ ? lane_->submit_archive_inventory() : Admission{initial_failure_};
    }
    ::pal::native_v1::persistence::ArchiveTaken take_archive(Number ticket) noexcept {
        Unlock unlock;
        return lane_ ? lane_->take_archive(ticket)
                     : ::pal::native_v1::persistence::ArchiveTaken{initial_failure_};
    }
    Reply close_async() noexcept {
        return {lane_ ? lane_->close_async() : initial_failure_};
    }
    Reply save(Packed value, bool rebase) noexcept {
        Unlock unlock;
        return lane_ ? lane_->save(std::move(value), rebase) : Reply{initial_failure_};
    }
};
class AsyncResidentJournal : public ResidentJournal {
  public:
    AsyncResidentJournal(std::string root, bool read_only)
        : ResidentJournal(std::move(root), read_only, true) {}
};
}
