#pragma once
#include "../history/checkpoint_recovery.hpp"
#include "../history/history_cut.hpp"
#include "../persistence/journal.hpp"
#include "pal_native/memory_checkpoint_metadata.hpp"
#include "pal_native/resident_manifest.hpp"
#include <memory>

namespace pal::native_v1::bootstrap {
// Cold proof of legacy terminal artifact records. Only the selected passive
// graph, under its held runtime/package lease, may acquire this evidence.
// No file content, path or handler authority is derived from these IDs.
enum class RetiredArtifactReadCode { unobserved, observed, storage, schema };
struct RetiredArtifactEvidence {
    RetiredArtifactReadCode code = RetiredArtifactReadCode::unobserved;
    int sqlite_code{};
    std::vector<std::string> ids{}; // sorted unique exact terminal IDs
    [[nodiscard]] bool covers(std::vector<std::string> const* required) const noexcept;
};
struct PassiveArtifactDatabase {
    std::string path;
};
// These are detached resident-affine owners. Installing them into a live
// runtime requires the existing cross-module restore and reference-protection
// transaction; constructing them confers no file, tool or execution authority.
struct ColdMemory {
    std::unique_ptr<history::TurnTable> records;
    std::unique_ptr<persistence::memory_metadata::Owner> metadata;
    std::unique_ptr<history::CutAuthority> cut;
    history::cold_record::RecoveryReferences references;
    std::vector<std::string> conversation_turns;
    RetiredArtifactEvidence retired_artifacts;
};

// The supported built-in passive module schemas. Actual installed
// composition selects the desired roster separately from these facts.
inline persistence::manifest::Module memory_declaration() {
    return {"memory", "6", {"1", "2", "3", "4", "5", "6"}, 100};
}
inline persistence::manifest::Module checklist_declaration() {
    return {"checklist", "1", {"1"}, 150};
}
inline persistence::manifest::Module execution_declaration() {
    return {"execution", "2", {"2"}, 200};
}
inline std::vector<persistence::manifest::Module> installed_passive_roster() {
    return {memory_declaration(), checklist_declaration(), execution_declaration()};
}
inline std::vector<persistence::manifest::Module> declared_passive_roster(bool checklist) {
    if (checklist)
        return installed_passive_roster();
    return {memory_declaration(), execution_declaration()};
}
// An owning selection made from the admitted installation, never from
// the stored checkpoint. The scope of this contract is passive owners.
struct InstalledPassiveRoster {
    std::vector<persistence::manifest::Module> modules;
};
// Explicit cold roster policies. The fixed comparison bundle keeps
// its original introduction policy; installed composition can also
// select or retire an exactly empty Checklist. Explicit diagnostics
// retain their exact roster unless that installed policy is selected.
enum class ColdRosterUpgrade { none, passive_execution_v2, declared_passive_v2 };
struct ColdRestoreInput {
    persistence::manifest::Query descriptors;
    std::vector<std::string> replay_shapes; // registered replay identities of the composition
    std::string repair_root;
    ColdRosterUpgrade roster_upgrade = ColdRosterUpgrade::none;
    std::optional<PassiveArtifactDatabase> passive_artifacts{};
};

enum class ColdRestoreCode {
    prepared,
    absent,
    journal,
    manifest,
    memory_metadata,
    reference_inventory,
    legacy_reference,
    replay_identity,
    history,
    cut_identity,
    cut
};
constexpr char const* cold_restore_stage(ColdRestoreCode code) noexcept {
    switch (code) {
    case ColdRestoreCode::prepared:
        return "prepared";
    case ColdRestoreCode::absent:
        return "absent";
    case ColdRestoreCode::journal:
        return "journal";
    case ColdRestoreCode::manifest:
        return "manifest";
    case ColdRestoreCode::memory_metadata:
        return "memory_metadata";
    case ColdRestoreCode::reference_inventory:
        return "reference_inventory";
    case ColdRestoreCode::legacy_reference:
        return "legacy_reference";
    case ColdRestoreCode::replay_identity:
        return "replay_identity";
    case ColdRestoreCode::history:
        return "history";
    case ColdRestoreCode::cut_identity:
        return "cut_identity";
    case ColdRestoreCode::cut:
        return "cut";
    }
    return "unknown";
}
struct ColdRestoreResult {
    ColdRestoreCode code;
    std::uint64_t sequence{};
    persistence::Failure journal_failure{};
    persistence::manifest::RecoveryCode manifest_failure{};
    persistence::manifest::Receipt manifest{};
    persistence::memory_metadata::Code metadata_failure{};
    std::string metadata_field{};
    history::TableOutcome history_failure{};
    history::Status cut_failure{};
    bool upgraded{};
    bool persisted_cut{};
    // Only after all Memory/History owners have been prepared. The opaque
    // shell carries the other module state for the enclosing transaction.
    persistence::Bytes module_shell{};
    std::unique_ptr<ColdMemory> memory{};
};

// Fresh owner graph is created only after authenticated absence, using
// the same native identity owner as legacy root migration.
[[nodiscard]] std::variant<std::unique_ptr<ColdMemory>, ColdRestoreCode> empty_memory() noexcept;
struct PrefixPromotion {
    history::TableOutcome history;
    history::Status cut = history::Status::ok;
    std::optional<history::Status> abort{};
    bool promoted = false;
};
// Capture the actual closed prefix on the owner thread; no epoch/compact
// generation changes and no external I/O in this publication.
[[nodiscard]] PrefixPromotion promote_closed_prefix(ColdMemory*) noexcept;

// Consume the actual durable read receipt, not a reconstructed JSON DTO.
// Failure returns no candidate. No external effect or live publication.
[[nodiscard]] ColdRestoreResult prepare_cold_restore(persistence::Reply journal,
                                                     ColdRestoreInput input) noexcept;
[[nodiscard]] ColdRestoreResult read_cold_restore(std::string runtime_root,
                                                  ColdRestoreInput input) noexcept;
}
