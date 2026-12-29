#pragma once
#include "../include/pal_native/transfer.hpp"
#include "../persistence/journal.hpp"
#include "pal_native/prompt_ir.hpp"
#include <array>
#include <map>
#include <set>
#include <openssl/sha.h>

namespace pal::native_v1::bootstrap {
// Detached history facts, never a path-access or file-operation request.
struct SnapshotHistoryRecord {
    std::string turn;
    std::uint64_t token;
    std::vector<ir::SnapshotRef> references;
};
struct SnapshotRecoveryFacts {
    std::string root;
    std::uint64_t table;
    std::vector<ir::SnapshotRef> original;
    std::vector<SnapshotHistoryRecord> history;
};
inline bool same_snapshot_content(ir::SnapshotRef const* a, ir::SnapshotRef const* b) noexcept {
    return a->snapshot_id == b->snapshot_id && a->path == b->path && a->digest == b->digest &&
           a->size_bytes == b->size_bytes;
}
inline persistence::Json snapshot_row(ir::SnapshotRef const* ref) {
    return {{"snapshot_id", ref->snapshot_id},
            {"path", ref->path},
            {"digest", ref->digest},
            {"size_bytes", ref->size_bytes},
            {"origin_call_id", ref->origin_call_id},
            {"coverage", ref->coverage}};
}
using SnapshotInventory = std::map<std::string, ir::SnapshotRef, std::less<>>;
struct SnapshotCustodyFacts {
    std::uint64_t table{};
    std::map<std::string, std::uint64_t, std::less<>> turns{};
    SnapshotInventory references{};
};
inline bool same_snapshot_custody(SnapshotCustodyFacts const* a,
                                  SnapshotCustodyFacts const* b) noexcept {
    if (a->table != b->table || a->turns != b->turns ||
        a->references.size() != b->references.size())
        return false;
    for (auto row = a->references.cbegin(); row != a->references.cend(); ++row) {
        auto found = b->references.find(row->first);
        if (found == b->references.end() || !same_snapshot_content(&row->second, &found->second))
            return false;
    }
    return true;
}
struct SnapshotCompactCut {
    std::uint64_t whole{};
    SnapshotCustodyFacts before, after;
    SnapshotInventory source{};
    SnapshotHistoryRecord summary{"compact-summary", 0, {}};
    // Rebind only captured immutable identities. Paths and coverage never
    // come from model output, and shared suffix references stay protected.
    bool retain(std::set<std::string> const* ids) {
        if (ids->empty())
            return true;
        if (!summary.token || !after.turns.emplace(summary.turn, summary.token).second)
            return false;
        for (auto id = ids->cbegin(); id != ids->cend(); ++id) {
            auto match = source.find(*id);
            if (match == source.end())
                return false;
            summary.references.push_back(match->second);
            after.references.emplace(*id, match->second);
        }
        return true;
    }
};
class PassiveCheckpointModules;
class PassiveCheckpointPlan;
class SnapshotCompactProof;
// Same exact source contract for ordinary custody and a detached reset
// successor. The current history table owns every key in the cursor.
template <class Keys>
[[nodiscard]] inline bool matches_snapshot_source(SnapshotCustodyFacts const* history,
                                                  ir::Json const* rows, std::uint64_t table,
                                                  Keys const* keys) {
    if (!table || table != history->table || !rows->is_array())
        return false;
    std::set<std::string_view> matched;
    for (auto key = keys->begin(); key != keys->end(); ++key) {
        auto found = history->turns.find(key->id);
        if (found == history->turns.end())
            continue;
        if (found->second != key->token || !matched.insert(found->first).second)
            return false;
    }
    if (matched.size() != history->turns.size())
        return false;
    // One physical snapshot can be retained by multiple historical turns.
    // Coverage/origin are descriptive and remain in their original records;
    // custody is the exact immutable content identity used by the Ledger.
    SnapshotInventory actual;
    for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row) {
        auto decoded = ir::decode_snapshot_reference(*row);
        auto* ref = std::get_if<ir::SnapshotRef>(&decoded);
        if (!ref)
            return false;
        auto found = actual.find(ref->snapshot_id);
        if (found == actual.end())
            actual.emplace(ref->snapshot_id, *ref);
        else if (!same_snapshot_content(&found->second, ref))
            return false;
    }
    if (actual.size() != history->references.size())
        return false;
    for (auto row = actual.cbegin(); row != actual.cend(); ++row) {
        auto found = history->references.find(row->first);
        if (found == history->references.end() ||
            !same_snapshot_content(&row->second, &found->second))
            return false;
    }
    return true;
}
using SnapshotContributionDigest = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
[[nodiscard]] inline bool
matches_snapshot_contribution(SnapshotContributionDigest expected,
                              std::vector<persistence::ModuleContribution> const* values) {
    bool found = false;
    for (auto value = (*values).cbegin(); value != (*values).cend(); ++value) {
        if (value->module_id != "execution")
            continue;
        if (found || value->schema_version != "2")
            return false;
        SnapshotContributionDigest digest{};
        if (!SHA256(value->payload.bytes.data(), value->payload.bytes.size(), digest.data()) ||
            digest != expected)
            return false;
        found = true;
    }
    return found;
}
// Proof is minted only after the recovered Execution ledger acquired
// the exact history owners. It binds the captured Execution contribution
// to the current checkpoint's reference inventory; not to file access.
class SnapshotCustodyProof final {
    SnapshotCustodyFacts history_;
    SnapshotContributionDigest digest_;
    SnapshotCustodyProof(SnapshotCustodyFacts history, SnapshotContributionDigest digest)
        : history_(transfer::move(history)), digest_(digest) {}
    friend class PassiveCheckpointModules;
    friend class SnapshotCompactProof;

  public:
    template <class Keys>
    [[nodiscard]] bool matches(ir::Json const* rows,
                               std::vector<persistence::ModuleContribution> const* values,
                               std::uint64_t table, Keys const* keys) const {
        return matches_snapshot_source(&history_, rows, table, keys) &&
               matches_snapshot_contribution(digest_, values);
    }
};
// An explicitly confirmed reset may transfer history ownership to durable
// retirement debt instead of dropping physical records from the checkpoint.
// This proof cannot authorize an unlink, sweep, file read, or compact.
class SnapshotResetProof final {
    SnapshotCustodyFacts source_;
    SnapshotContributionDigest successor_;
    std::size_t pending_;
    SnapshotResetProof(SnapshotCustodyFacts source, SnapshotContributionDigest successor,
                       std::size_t pending)
        : source_(transfer::move(source)), successor_(successor), pending_(pending) {}
    friend class PassiveCheckpointPlan;

  public:
    template <class Keys>
    [[nodiscard]] bool matches(ir::Json const* source,
                               std::vector<persistence::ModuleContribution> const* values,
                               std::uint64_t table, Keys const* keys) const {
        return matches_snapshot_source(&source_, source, table, keys) &&
               matches_snapshot_contribution(successor_, values);
    }
    [[nodiscard]] std::size_t pending() const noexcept {
        return pending_;
    }
};
// A detached physical Compact proof binds both sides of the exact cut.
// It authorizes checkpoint publication only, never a physical file effect.
class SnapshotCompactProof final {
    SnapshotCompactCut cut_;
    SnapshotContributionDigest digest_;
    SnapshotCompactProof(SnapshotCompactCut cut, SnapshotContributionDigest digest)
        : cut_(transfer::move(cut)), digest_(digest) {}
    friend class PassiveCheckpointPlan;

  public:
    [[nodiscard]] std::set<std::string> selected() const {
        std::set<std::string> ids;
        for (auto it = cut_.summary.references.cbegin(); it != cut_.summary.references.cend(); ++it)
            ids.insert(it->snapshot_id);
        return ids;
    }
    [[nodiscard]] ir::Json summary_rows() const {
        auto rows = ir::Json::array();
        for (auto it = cut_.summary.references.cbegin(); it != cut_.summary.references.cend(); ++it)
            rows.push_back(snapshot_row(&*it));
        return rows;
    }
    [[nodiscard]] bool matches(SnapshotCompactCut* cut) const noexcept {
        auto ids = selected();
        if (!cut->retain(&ids))
            return false;
        return cut_.whole == cut->whole && same_snapshot_custody(&cut_.before, &cut->before) &&
               same_snapshot_custody(&cut_.after, &cut->after);
    }
    [[nodiscard]] bool
    matches_contributions(std::vector<persistence::ModuleContribution> const* values) const {
        return matches_snapshot_contribution(digest_, values);
    }
    [[nodiscard]] std::optional<SnapshotCustodyProof> retained() const {
        if (cut_.after.references.empty())
            return {};
        return SnapshotCustodyProof(cut_.after, digest_);
    }
    void copy_retained_references(std::vector<ir::SnapshotRef>* values) const {
        values->reserve(cut_.after.references.size());
        values->clear();
        for (auto row = cut_.after.references.cbegin(); row != cut_.after.references.cend(); ++row)
            values->push_back(row->second);
    }
};
}
