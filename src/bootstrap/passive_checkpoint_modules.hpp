#pragma once
#include "../include/pal_native/storage/owner.hpp"
#include "../persistence/journal.hpp"
#include "logical_retirement_contract.hpp"
#include "snapshot_custody.hpp"
#include "../persistence/snapshot_cleanup_contract.hpp"
#include "../persistence/snapshot_transaction.hpp"
#include "pal_native/resident_manifest.hpp"
#include <memory>

namespace pal::native_v1::bootstrap {
// Detached, type-erased evidence from a state-only module. These outcomes
// carry no operation, execution or file-access authority.
enum class PassiveStage { bind, decode, capture, prepare, install, finish, transaction, observe };
struct PassiveDomainFailure {
    int code;
    std::size_t index;
    persistence::Failure storage;
};
struct PassiveModuleFault {
    std::string module;
    PassiveStage stage;
    std::variant<persistence::manifest::Code, persistence::Failure, PassiveDomainFailure,
                 persistence::snapshot_transaction::Code>
        evidence;
};
template <class T> using PassiveOutcome = std::variant<T, PassiveModuleFault>;
using PassiveContributions = std::vector<persistence::ModuleContribution>;
struct PassiveCheckpointCapture {
    PassiveContributions values;
    std::optional<SnapshotCustodyProof> snapshots;
};
// Only the explicit checklist prompt facts, not its persisted DTO or
// operation authority. Absent module and inactive plan are distinct.
struct ChecklistFacts {
    bool active = false;
    std::vector<std::string> remaining;
};

// Published only from a fully prepared, installed and finished detached
// graph. The owner is resident-affine; callers receive owning values only.
class PassiveCheckpointModules final {
    class Impl;
    std::unique_ptr<Impl> impl_;
    explicit PassiveCheckpointModules(std::unique_ptr<Impl>);
    friend std::unique_ptr<PassiveCheckpointModules>
        storage::try_owner<PassiveCheckpointModules, std::unique_ptr<Impl>>(
            std::unique_ptr<Impl>) noexcept;
    friend class PassiveCheckpointPlan;

  public:
    ~PassiveCheckpointModules();
    PassiveCheckpointModules(PassiveCheckpointModules const&) = delete;
    PassiveCheckpointModules& operator=(PassiveCheckpointModules const&) = delete;
    [[nodiscard]] PassiveOutcome<PassiveContributions> capture();
    [[nodiscard]] PassiveOutcome<PassiveCheckpointCapture> capture_checkpoint();
    [[nodiscard]] bool has_snapshot_records() const noexcept;
    [[nodiscard]] std::size_t pending_snapshot_retirements() const noexcept;
    [[nodiscard]] PassiveOutcome<std::optional<ChecklistFacts>> checklist_facts() const;
    [[nodiscard]] std::optional<PassiveModuleFault> record_user(std::string turn);
};

struct PassiveRetirementCandidate {
    std::unique_ptr<PassiveCheckpointModules> modules;
    PassiveContributions contributions;
    LogicalRetirementProof proof;
    PassiveContributions source;
    std::optional<SnapshotCompactProof> snapshots{};
    // The candidate is cold and detached. Refuse publication if any live
    // passive contribution changed during the asynchronous Compact.
    [[nodiscard]] bool matches_source(PassiveContributions const* live) const noexcept {
        if (source.size() != live->size())
            return false;
        for (std::size_t i = 0; i < source.size(); ++i)
            if (source[i].module_id != (*live)[i].module_id ||
                source[i].schema_version != (*live)[i].schema_version ||
                source[i].payload.bytes != (*live)[i].payload.bytes)
                return false;
        return true;
    }
};
struct PassiveSnapshotResetCandidate {
    std::unique_ptr<PassiveCheckpointModules> modules;
    PassiveContributions contributions;
    LogicalRetirementProof logical;
    SnapshotResetProof snapshots;
};
struct PassiveSnapshotCleanupCandidate {
    std::unique_ptr<PassiveCheckpointModules> modules;
    persistence::snapshot_retirement::Plan plan;
};
// Startup declares actual module factories once. Unknown declarations are
// refused, rather than treating the recovered shell as a module owner.
// Memory is independently prepared/captured by the Memory checkpoint port.
class PassiveCheckpointPlan final {
    struct Detached;
    class Impl;
    std::unique_ptr<Impl> impl_;
    explicit PassiveCheckpointPlan(std::unique_ptr<Impl>);
    friend std::unique_ptr<PassiveCheckpointPlan>
        storage::try_owner<PassiveCheckpointPlan, std::unique_ptr<Impl>>(
            std::unique_ptr<Impl>) noexcept;

  public:
    ~PassiveCheckpointPlan();
    PassiveCheckpointPlan(PassiveCheckpointPlan const&) = delete;
    PassiveCheckpointPlan& operator=(PassiveCheckpointPlan const&) = delete;
    [[nodiscard]] static PassiveOutcome<std::unique_ptr<PassiveCheckpointPlan>>
    bind(std::vector<persistence::manifest::Module>, std::string snapshot_root);
    [[nodiscard]] static PassiveOutcome<std::unique_ptr<PassiveCheckpointPlan>>
    bind(std::vector<persistence::manifest::Module> modules) {
        return bind(transfer::move(modules), {});
    }

    // Inputs come from the actual authenticated MemoryCheckpoint admission:
    // its normalized detached shell, or authenticated absence.
    [[nodiscard]] PassiveOutcome<std::unique_ptr<PassiveCheckpointModules>>
    restore(persistence::Bytes shell, bool existed, std::vector<ir::SnapshotRef> original,
            std::vector<SnapshotHistoryRecord> history, std::uint64_t table);
    [[nodiscard]] PassiveOutcome<std::unique_ptr<PassiveCheckpointModules>>
    restore(persistence::Bytes shell, bool existed) {
        return restore(transfer::move(shell), existed, {}, {}, 0);
    }

    // Bind only receipts from the current tool producer. The checkpoint
    // inventory subsequently proves exact agreement with published L1.
    [[nodiscard]] std::optional<PassiveModuleFault>
    bind_turn_captures(PassiveCheckpointModules*, std::uint64_t table, SnapshotHistoryRecord);
    // Prepare an isolated successor via the generated module restore
    // transaction; never mutate the live logical owner while a Compact is
    // being assessed or submitted. Reset prepares a fresh graph.
    [[nodiscard]] PassiveOutcome<PassiveRetirementCandidate>
    prepare_result_retirement(PassiveCheckpointModules*, history::LogicalResultCut);
    [[nodiscard]] PassiveOutcome<PassiveRetirementCandidate>
    prepare_snapshot_compact(PassiveCheckpointModules*, history::LogicalResultCut,
                             SnapshotCompactCut);
    [[nodiscard]] PassiveOutcome<PassiveSnapshotResetCandidate>
    prepare_snapshot_reset(PassiveCheckpointModules*, history::LogicalResultCut);
    [[nodiscard]] PassiveOutcome<PassiveSnapshotCleanupCandidate>
    prepare_snapshot_cleanup(PassiveCheckpointModules*);
};
}
