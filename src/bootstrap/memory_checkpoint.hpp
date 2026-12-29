#pragma once
#include "cold_restore.hpp"
#include "logical_retirement_contract.hpp"
#include "snapshot_custody.hpp"
#include "compact_opaque_candidate.hpp"
#include "../persistence/reset_commit.hpp"
#include "pal_native/archive_outbox.hpp"
#define SM_DEF "round_queue_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::persistence {
class Lane;
}
namespace pal::native_v1::bootstrap {
// Owner-visible queued round receipt lifecycle. Queue capacity and exact lane
// ordering are explicit runtime guards outside this generated topology.
struct RoundQueuePhaseMachine final : jacquard::RoundQueuePhase::Machine<RoundQueuePhaseMachine> {

    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
static_assert(RoundQueuePhaseMachine::validate_rulebook());
// Native Memory/history checkpoint composition. Other module state is
// admitted only as exact detached contributions from the enclosing owner
// graph. The live result-retention transaction remains a separate owner.
enum class MemoryCheckpointCode {
    ok,
    wrong_owner,
    unavailable,
    busy,
    manifest,
    unobserved,
    graph_mismatch,
    overflow,
    cut,
    history,
    metadata,
    reference_owner,
    storage,
    archive
};
struct MemoryContributionFailure {
    persistence::manifest::Code code;
    std::string module;
};
struct MemoryCheckpointAdmission {
    MemoryCheckpointCode code = MemoryCheckpointCode::ok;
    persistence::Failure storage{};
    history::TableOutcome history{};
    history::Status cut{};
    persistence::memory_metadata::Code metadata{};
    std::uint64_t ticket{};
    int fd = -1;
    // True only for an exact queued round receipt: accepted into the storage
    // FIFO, not durable and not joined by this admission.
    bool queued = false;
    std::optional<MemoryContributionFailure> contribution_failure{};
};
// A compact must join the actual detached reference owners. Read-only
// check used before a Compact request and again before install.
[[nodiscard]] std::variant<SnapshotCompactCut, history::TableOutcome>
snapshot_compact_cut(ColdMemory const*, std::uint64_t whole);
[[nodiscard]] MemoryCheckpointAdmission
reference_retirement_admission(ColdMemory const*, std::optional<std::uint64_t> cut,
                               LogicalRetirementProof const* proof,
                               SnapshotCompactProof const* snapshots) noexcept;
[[nodiscard]] inline MemoryCheckpointAdmission
reference_retirement_admission(ColdMemory const* memory) noexcept {
    return reference_retirement_admission(memory, {}, nullptr, nullptr);
}

[[nodiscard]] inline MemoryCheckpointAdmission
reference_retirement_admission(ColdMemory const* memory,
                               std::optional<std::uint64_t> cut) noexcept {
    return reference_retirement_admission(memory, transfer::move(cut), nullptr, nullptr);
}

struct MemoryRestoreJoin {
    persistence::Failure transport{};
    bool ready = false;
    std::optional<ColdRestoreResult> recovery{};
};
struct MemorySaveJoin {
    persistence::Failure transport{};
    bool ready = false;
    persistence::Reply reply{};
};
struct MemoryResetJoin {
    persistence::Failure transport{};
    bool ready = false;
    std::optional<persistence::ResetStorageReceipt> receipt{};
    // Only the exact successful durable save yields a new owning graph.
    // A subsequent archive failure is still a failure, requiring recovery.
    std::unique_ptr<ColdMemory> replacement{};
    persistence::Failure cleanup{};
};
// Detached evidence of exactly one staged archive; this is not a
// history-install permit. The resident must revalidate its run and cut
// before using the header in the prepared summary.
struct MemoryArchiveSource {
    history::OwnerStamp stamp;
    history::FrozenSpanPin pin;
    std::optional<history::TurnKey> active_tail{};
};
struct MemoryArchiveStaged {
    std::uint64_t table, checkpoint_sequence;
    history::OwnerStamp cut;
    std::string run, candidate, source_stamp, header;
    std::optional<history::FixedPreambleCommit> next_preamble{};
    std::optional<history::TurnKey> active_tail{};
};
struct MemoryArchiveJoin {
    persistence::Failure transport{};
    bool ready = false;
    std::optional<persistence::archive_outbox::Receipt> storage{};
    std::optional<MemoryArchiveStaged> staged{};
};
// In-memory publication and the subsequent durable checkpoint admission
// are separate facts. A failed checkpoint must never be reported as a
// durable compact. Caller owns fencing until the actual save is joined.
struct MemoryCompactInstall {
    MemoryCheckpointAdmission admission{};
    bool installed = false;
    std::optional<CompactCandidateFailure> candidate_failure{};
    std::optional<history::OwnerStamp> cut{};
    std::optional<history::TableOutcome> abort_table{};
    std::optional<history::Status> abort_cut{};
    std::vector<std::string> retired{};
    bool history_published = false;
    history::TableNumber active_successor{};
};
struct MemoryArchiveReconcileJoin {
    persistence::Failure transport{};
    bool ready = false;
    persistence::Failure checkpoint{};
    std::optional<persistence::archive_outbox::ReconcileReceipt> archive{};
    std::optional<persistence::snapshot_retirement::Settlement> cleanup{};
};
// Joined facts only. Do not copy the cursor or walk the outbox for diagnostics.
struct CheckpointObservation {
    MemoryCheckpointCode code;
    std::optional<std::uint64_t> sequence;
    std::string directory;
    bool archive_debt{};
};
struct MemoryCheckpointView {
    MemoryCheckpointCode code = MemoryCheckpointCode::ok;
    std::optional<std::uint64_t> sequence{};
    history::CheckpointCursor cursor{};
};

class MemoryCheckpoint final {
    const ThreadAffinity owner_{};
    ColdRestoreInput restore_;
    std::string archive_directory_;
    persistence::manifest::Receipt manifest_;
    std::unique_ptr<persistence::Lane> lane_;
    std::optional<std::uint64_t> sequence_;
    std::uint64_t bound_table_ = 0;
    std::string stored_spec_;
    std::optional<history::CheckpointCursor> cursor_{std::in_place};
    // Latest owner-local capture cursor, which may include queued rounds not
    // yet joined as durable. Kept separate from the durable joined cursor.
    std::optional<history::CheckpointCursor> capture_cursor_;
    std::optional<history::CheckpointCursor> queued_cursor_;
    std::optional<history::RoundCapture> round_capture_;
    std::optional<history::OwnerStamp> queued_cut_;
    RoundQueuePhaseMachine round_phase_;
    bool round_queue_active_ = false;
    // Only joined saves/current-format restores can authorize archive effects.
    // A restored table keeps its separate key baseline until the first save.
    std::optional<history::OwnerStamp> durable_cut_;
    std::optional<history::CheckpointCursor> restored_archive_cursor_;
    // A successful reset head may have unresolved calendar publication.
    // Keep the exact durable sequence fenced until its archive join succeeds.
    std::optional<std::uint64_t> reset_archive_debt_;
    // A durable compact of L while R is active must reconcile its exact
    // preserved right token before a new checkpoint can advance the graph.
    struct ActiveCompactDebt {
        std::uint64_t sequence;
        history::OwnerStamp cut;
        history::TurnKey right;
    };
    std::optional<ActiveCompactDebt> active_compact_debt_;
    enum class Operation { read, save, archive_stage, archive_reconcile, reset, round_flush };
    struct Pending {
        Operation operation;
        std::uint64_t ticket;
        history::CheckpointCursor candidate;
        std::optional<MemoryArchiveStaged> archive{};
        std::optional<history::OwnerStamp> cut{};
        std::unique_ptr<ColdMemory> replacement{};
        std::size_t cleanup_count{};
    };
    std::optional<Pending> pending_;
    std::optional<MemoryArchiveStaged> staged_;

    [[nodiscard]] bool on_owner() const noexcept {
        return owner_.here();
    }
    void invalidate() noexcept;
    struct PreparedModules {
        std::vector<persistence::ModuleContribution> values;
    };
    [[nodiscard]] MemoryCheckpointAdmission save_admission() const noexcept;
    [[nodiscard]] std::variant<PreparedModules, MemoryCheckpointAdmission>
    prepare_modules(std::vector<persistence::ModuleContribution>,
                    bool validate_payloads) const noexcept;
    [[nodiscard]] MemoryCheckpointAdmission begin_save_prepared(ColdMemory*, std::string stage,
                                                                PreparedModules, bool rebase,
                                                                std::optional<SnapshotCustodyProof>,
                                                                bool allow_queue) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission
    begin_save_prepared(ColdMemory* memory, std::string stage, PreparedModules modules, bool rebase,
                        std::optional<SnapshotCustodyProof> proof) noexcept {
        return begin_save_prepared(memory, transfer::move(stage), transfer::move(modules), rebase,
                                   transfer::move(proof), false);
    }

    using CompactDocument = std::variant<std::string, CompactOpaqueCandidate>;
    [[nodiscard]] MemoryCompactInstall begin_install_compact(
        ColdMemory*, MemoryArchiveSource, std::string run, std::string candidate, CompactDocument,
        std::string timestamp, std::vector<persistence::ModuleContribution>,
        std::optional<LogicalRetirementProof>, std::optional<SnapshotCompactProof>) noexcept;

  public:
    // The key has already been resolved by the existing deployment-key owner.
    // This constructor does not provision credentials or choose a runtime root.
    MemoryCheckpoint(std::string runtime_root, persistence::Key key, ColdRestoreInput descriptors);
    ~MemoryCheckpoint();
    MemoryCheckpoint(MemoryCheckpoint const&) = delete;
    MemoryCheckpoint& operator=(MemoryCheckpoint const&) = delete;
    [[nodiscard]] MemoryCheckpointAdmission status() const noexcept;
    [[nodiscard]] MemoryCheckpointAdmission begin_restore() noexcept;
    [[nodiscard]] MemoryRestoreJoin take_restore(std::uint64_t ticket) noexcept;
    // Synchronous owner-local capture only: the borrowed graph does not escape
    // this call. Its native detached values go to the FF storage lane.
    [[nodiscard]] MemoryCheckpointAdmission begin_save(ColdMemory* memory, std::string stage,
                                                       bool rebase) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission begin_save(ColdMemory* memory,
                                                       std::string stage) noexcept {
        return begin_save(memory, transfer::move(stage), false);
    }

    // The caller's other actual owners must contribute every non-Memory
    // module exactly once at its declared current schema. There is no
    // automatic reuse of recovered opaque values or omission of a module.
    [[nodiscard]] MemoryCheckpointAdmission
    begin_save(ColdMemory* memory, std::string stage,
               std::vector<persistence::ModuleContribution> contributions, bool rebase,
               std::optional<SnapshotCustodyProof>) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission
    begin_save(ColdMemory* memory, std::string stage,
               std::vector<persistence::ModuleContribution> contributions) noexcept {
        return begin_save(memory, transfer::move(stage), transfer::move(contributions), false, {});
    }

    [[nodiscard]] MemoryCheckpointAdmission
    begin_save(ColdMemory* memory, std::string stage,
               std::vector<persistence::ModuleContribution> contributions, bool rebase) noexcept {
        return begin_save(memory, transfer::move(stage), transfer::move(contributions), rebase, {});
    }

    [[nodiscard]] MemorySaveJoin take_save(std::uint64_t ticket) noexcept;
    // Attempt to enqueue one intermediate tool-round capture into the storage
    // FIFO. Returns ok with queued=false when the caller must use the joined path.
    [[nodiscard]] MemoryCheckpointAdmission
    begin_round_save_queued(ColdMemory* memory, std::string stage,
                            std::vector<persistence::ModuleContribution> contributions, bool rebase,
                            std::optional<SnapshotCustodyProof>) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission
    begin_round_save_queued(ColdMemory* memory, std::string stage,
                            std::vector<persistence::ModuleContribution> contributions) noexcept {
        return begin_round_save_queued(memory, transfer::move(stage), transfer::move(contributions),
                                       false, {});
    }

    [[nodiscard]] bool round_queue_active() const noexcept {
        return round_queue_active_;
    }
    // Join every previously queued round write without appending a checkpoint.
    [[nodiscard]] MemoryCheckpointAdmission begin_round_flush() noexcept;
    [[nodiscard]] MemorySaveJoin take_round_flush(std::uint64_t ticket) noexcept;
    // Only an explicitly confirmed reset of a closed, durable local history
    // may use this operation. New module contributions must come from the
    // enclosing graph's prepared fresh owners. The old graph is not mutated.
    [[nodiscard]] MemoryCheckpointAdmission
    begin_reset(ColdMemory* source, std::string operation, std::string timezone,
                std::vector<persistence::ModuleContribution> fresh,
                std::optional<LogicalRetirementProof> proof,
                std::optional<SnapshotResetProof> snapshots,
                std::optional<persistence::snapshot_retirement::Plan> cleanup) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission
    begin_reset(ColdMemory* source, std::string operation, std::string timezone,
                std::vector<persistence::ModuleContribution> fresh) noexcept {
        return begin_reset(source, transfer::move(operation), transfer::move(timezone),
                           transfer::move(fresh), {}, {}, {});
    }

    [[nodiscard]] MemoryResetJoin take_reset(std::uint64_t ticket) noexcept;
    // Source is an owner-local immutable observation. A READY run is
    // necessary but not sufficient: the exact captured cut/generation, table,
    // messages, record headers and current candidate are all checked.
    [[nodiscard]] MemoryCheckpointAdmission
    begin_compact_archive(ColdMemory const*, MemoryArchiveSource, std::string run,
                          std::string candidate, std::string timezone,
                          std::optional<history::FixedPreambleCommit> next_preamble) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission
    begin_compact_archive(ColdMemory const* memory, MemoryArchiveSource source, std::string run,
                          std::string candidate, std::string timezone) noexcept {
        return begin_compact_archive(memory, transfer::move(source), transfer::move(run),
                                     transfer::move(candidate), transfer::move(timezone), {});
    }

    [[nodiscard]] MemoryArchiveJoin take_compact_archive(std::uint64_t ticket) noexcept;
    // Requires the owner's internally retained successful archive receipt.
    // The candidate document is independently revalidated and identity-
    // checked, not accepted as an arbitrary caller-authored history seed.
    [[nodiscard]] MemoryCompactInstall
    begin_install_compact_text(ColdMemory*, MemoryArchiveSource, std::string run,
                               std::string candidate, std::string document, std::string timestamp,
                               std::vector<persistence::ModuleContribution> contributions,
                               std::optional<LogicalRetirementProof> proof,
                               std::optional<SnapshotCompactProof> snapshots) noexcept;
    [[nodiscard]] MemoryCompactInstall
    begin_install_compact_text(ColdMemory* memory, MemoryArchiveSource source, std::string run,
                               std::string candidate, std::string document,
                               std::string timestamp) noexcept {
        return begin_install_compact_text(memory, transfer::move(source), transfer::move(run),
                                          transfer::move(candidate), transfer::move(document),
                                          transfer::move(timestamp), {}, {}, {});
    }

    [[nodiscard]] MemoryCompactInstall begin_install_compact_text(
        ColdMemory* memory, MemoryArchiveSource source, std::string run, std::string candidate,
        std::string document, std::string timestamp,
        std::vector<persistence::ModuleContribution> contributions) noexcept {
        return begin_install_compact_text(memory, transfer::move(source), transfer::move(run),
                                          transfer::move(candidate), transfer::move(document),
                                          transfer::move(timestamp), transfer::move(contributions),
                                          {}, {});
    }

    [[nodiscard]] MemoryCompactInstall
    begin_install_compact_opaque(ColdMemory*, MemoryArchiveSource, std::string run,
                                 std::string candidate, CompactOpaqueCandidate,
                                 std::string timestamp,
                                 std::vector<persistence::ModuleContribution> contributions,
                                 std::optional<LogicalRetirementProof> proof,
                                 std::optional<SnapshotCompactProof> snapshots) noexcept;
    [[nodiscard]] MemoryCompactInstall
    begin_install_compact_opaque(ColdMemory* memory, MemoryArchiveSource source, std::string run,
                                 std::string candidate, CompactOpaqueCandidate opaque,
                                 std::string timestamp) noexcept {
        return begin_install_compact_opaque(memory, transfer::move(source), transfer::move(run),
                                            transfer::move(candidate), transfer::move(opaque),
                                            transfer::move(timestamp), {}, {}, {});
    }

    // Reconciliation accepts only the current joined checkpoint's exact
    // table/cut and closed identity membership. The storage lane retains
    // the authenticated journal head guard through the archive effect.
    [[nodiscard]] MemoryCheckpointAdmission
    begin_archive_reconcile(ColdMemory*,
                            std::optional<persistence::snapshot_retirement::Plan> cleanup) noexcept;
    [[nodiscard]] MemoryCheckpointAdmission begin_archive_reconcile(ColdMemory* memory) noexcept {
        return begin_archive_reconcile(memory, {});
    }

    [[nodiscard]] MemoryArchiveReconcileJoin take_archive_reconcile(std::uint64_t ticket) noexcept;
    [[nodiscard]] CheckpointObservation observation() const {
        if (!on_owner())
            return {MemoryCheckpointCode::wrong_owner, {}, {}};
        return {status().code, sequence_, archive_directory_,
                reset_archive_debt_.has_value() || active_compact_debt_.has_value()};
    }
    [[nodiscard]] MemoryCheckpointView view() const;
    [[nodiscard]] persistence::Failure close() noexcept;
};
}
