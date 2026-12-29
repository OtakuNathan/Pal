#pragma once
#include "journal.hpp"
#include "snapshot_cleanup_receipt.hpp"
#include "pal_native/archive_outbox.hpp"
#define SM_DEF "reset_commit_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::persistence {
struct ResetStorageReceipt;
struct ResetCommitMachine final : jacquard::ResidentResetCommit::Machine<ResetCommitMachine> {
    [[nodiscard]] ResetStorageReceipt reject(ResetStorageReceipt result) noexcept;
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(ResetCommitMachine::validate_rulebook());
// Owned by a single FF storage task. All source membership and the
// successor payload are detached from the resident's actual owners.
struct ResetStorageCommand {
    std::uint64_t sequence;
    archive_outbox::Checkpoint source;
    archive_outbox::PreparedBatch archive;
    std::string successor;
    HistoryShellValue shell;
    PackedValue history;
    memory_metadata::WriteQuery metadata;
    std::optional<snapshot_retirement::Plan> cleanup;
};
struct ResetStorageReceipt {
    ResetCommitMachine::State phase = ResetCommitMachine::State::New;
    Failure source_guard{}, source_release{}, target_guard{}, target_release{};
    std::optional<archive_outbox::ReconcileReceipt> prior{}, reconciled{};
    std::optional<archive_outbox::Receipt> staged{}, targeted{};
    std::optional<Reply> saved{};
    std::optional<snapshot_retirement::Settlement> cleanup{};
};
inline ResetStorageReceipt ResetCommitMachine::reject(ResetStorageReceipt result) noexcept {
    (void)dispatch<Event::Fail>();
    result.phase = state();
    return result;
}
inline bool reset_archive_committed(archive_outbox::Receipt value) noexcept {
    return value.code == archive_outbox::Code::ok &&
           value.extent == archive_outbox::Extent::committed && !value.system && !value.cleanup;
}
}
