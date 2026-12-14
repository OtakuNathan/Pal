#pragma once
#include <cerrno>
#include <filesystem>
#include <sys/stat.h>
#include "owner_cell.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <variant>
#define SM_DEF "snapshot_ref_phase.inc"
#include "jacquard/machine.hpp"
#define SM_DEF "snapshot_ledger_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::execution::snapshots {
struct RefMachine final : jacquard::SnapshotRefPhase::Machine<RefMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, RefMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
struct LedgerMachine final : jacquard::SnapshotLedgerPhase::Machine<LedgerMachine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, LedgerMachine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(RefMachine::validate_rulebook());
static_assert(LedgerMachine::validate_rulebook());
enum class Code { ok = 0, invalid, conflict, retiring, stale, closed, full, busy, overflow };
template <class T> struct Receipt {
    Code code;
    T value{};
};
using Status = Receipt<bool>;
struct LedgerNumber {
    std::uint64_t value = 0;
    auto operator<=>(LedgerNumber const&) const = default;
};
struct ClaimNumber {
    std::uint64_t value = 0;
    auto operator<=>(ClaimNumber const&) const = default;
};
struct Ref {
    std::string id, path, digest;
    std::uint64_t size;
    std::string origin, coverage;
};
enum class OwnerKind { history = 1, request, named, loan, restore, preview };
struct OwnerKey {
    OwnerKind kind;
    std::string scope, turn;
    auto operator<=>(OwnerKey const&) const = default;
};
struct PreviewAccess {
    std::string root;
    Ref ref;
    OwnerKey loan;
};
struct PendingKey {
    std::string lifetime, call;
    auto operator<=>(PendingKey const&) const = default;
};
struct OwnerUpdate {
    OwnerKey owner;
    std::vector<Ref> refs;
};
struct Transfer {
    std::vector<OwnerUpdate> successors;
    std::vector<OwnerKey> retire;
};
struct PendingUpdate {
    PendingKey key;
    std::vector<Ref> refs;
};
struct PinRequest {
    std::string history, turn;
};
struct Claim {
    ClaimNumber ticket;
    Ref ref;
};
struct Settlement {
    ClaimNumber ticket;
    std::string id;
    bool removed;
};
using Ids = std::set<std::string, std::less<>>;
struct SweepNumber {
    std::uint64_t value = 0;
    auto operator<=>(SweepNumber const&) const = default;
};
struct SweepPlan {
    SweepNumber number;
    std::string root;
    Ids retained;
};
using Owners = std::map<OwnerKey, Ids>;
using Pending = std::map<PendingKey, Ids>;
struct Node {
    Ref ref;
    RefMachine lifecycle;
    std::uint64_t order;
    ClaimNumber claim{};
};
using Nodes = std::map<std::string, Node, std::less<>>;
class Ledger {
    std::string root_, identity_;
    LedgerMachine lifecycle_;
    Nodes nodes_;
    Owners owners_;
    Pending pending_;
    std::uint64_t next_order_ = 1, next_claim_ = 1, next_loan_ = 1, next_sweep_ = 1;
    SweepNumber sweep_{};
    struct PreparedRefs {
        Nodes new_nodes;
        std::map<std::string, Ref, std::less<>> updates;
        std::uint64_t next_order;
    };
    [[nodiscard]] bool valid(Ref const& ref) const {
        return ref.id.size() == 32 &&
               std::all_of(
                   ref.id.begin(), ref.id.end(),
                   [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }) &&
               ref.path == root_ + "/" + ref.id + ".txt";
    }
    static bool same_content(Ref const& a, Ref const& b) noexcept {
        return a.id == b.id && a.path == b.path && a.digest == b.digest && a.size == b.size;
    }
    [[nodiscard]] Code stage(PreparedRefs& prepared, Ref ref, bool admit_new = false) const {
        if (!valid(ref))
            return Code::invalid;
        auto current = nodes_.find(ref.id);
        if (current != nodes_.end()) {
            if (current->second.lifecycle.state() != RefMachine::State::Live)
                return Code::retiring;
            if (!same_content(current->second.ref, ref))
                return Code::conflict;
            auto key = ref.id;
            prepared.updates.insert_or_assign(std::move(key), std::move(ref));
            return Code::ok;
        }
        auto staged = prepared.new_nodes.find(ref.id);
        if (staged != prepared.new_nodes.end()) {
            if (!same_content(staged->second.ref, ref))
                return Code::conflict;
            staged->second.ref = std::move(ref);
            return Code::ok;
        }
        if (!admit_new)
            return Code::stale;
        if (!prepared.next_order)
            return Code::overflow;
        auto id = ref.id;
        prepared.new_nodes.emplace(std::move(id),
                                   Node{std::move(ref), {}, prepared.next_order++, {}});
        return Code::ok;
    }
    [[nodiscard]] Code commit(PreparedRefs prepared) noexcept {
        for (auto const& [id, _] : prepared.updates)
            if (!nodes_.contains(id))
                return Code::stale;
        for (auto const& [id, _] : prepared.new_nodes)
            if (nodes_.contains(id))
                return Code::conflict;
        nodes_.merge(prepared.new_nodes);
        for (auto& [id, ref] : prepared.updates)
            nodes_.find(id)->second.ref = std::move(ref);
        next_order_ = prepared.next_order;
        return Code::ok;
    }
    void install_owners(Owners replacement) noexcept {
        for (auto it = replacement.begin(); it != replacement.end();) {
            auto entry = it++;
            owners_.erase(entry->first);
            if (!entry->second.empty())
                owners_.insert(replacement.extract(entry));
        }
    }
    static OwnerKey request(std::string turn) {
        return {OwnerKind::request, std::move(turn), {}};
    }
    static OwnerKey restoring() {
        return {OwnerKind::restore, "restore", {}};
    }
    static bool valid_owner(OwnerKey const& owner) noexcept {
        switch (owner.kind) {
        case OwnerKind::history:
            return !owner.scope.empty() && !owner.turn.empty();
        case OwnerKind::request:
            return owner.turn.empty();
        case OwnerKind::named:
        case OwnerKind::loan:
        case OwnerKind::restore:
        case OwnerKind::preview:
            return !owner.scope.empty() && owner.turn.empty();
        }
        return false;
    }

  public:
    explicit Ledger(std::string root, std::string identity)
        : root_(std::move(root)), identity_(std::move(identity)) {}
    [[nodiscard]] std::string location() const {
        return root_;
    }
    // Path preflight on the snapshot owner. It does not grant file-read
    // authority or change ledger ownership.
    [[nodiscard]] Status validate_history_references(std::vector<Ref> const& refs) const noexcept {
        for (auto const& ref : refs) {
            if (!valid(ref))
                return {Code::invalid};
            struct stat info{};
            if (::lstat(ref.path.c_str(), &info) == 0) {
                if (S_ISLNK(info.st_mode))
                    return {Code::invalid};
            } else if (errno != ENOENT && errno != ENOTDIR && errno != ELOOP)
                return {Code::invalid};
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status validate_restore_references(std::vector<Ref> const& refs) const noexcept {
        if (refs.empty())
            return {Code::ok, true};
        // At cold restore, retain the legacy path-resolution check as well
        // as the existing exact native path and final-entry symlink guards.
        // Do not add a directory resolution to each hot History check.
        std::error_code error;
        auto resolved = std::filesystem::weakly_canonical(root_, error);
        if (error || resolved != std::filesystem::path(root_))
            return {Code::invalid};
        return validate_history_references(refs);
    }
    [[nodiscard]] bool conservative() const noexcept {
        return lifecycle_.state() == LedgerMachine::State::Conservative ||
               lifecycle_.state() == LedgerMachine::State::SweepingConservative;
    }
    [[nodiscard]] bool sweeping() const noexcept {
        return lifecycle_.state() == LedgerMachine::State::Sweeping ||
               lifecycle_.state() == LedgerMachine::State::SweepingConservative;
    }
    [[nodiscard]] bool closed() const noexcept {
        return lifecycle_.state() == LedgerMachine::State::Closed;
    }
    [[nodiscard]] bool can_close() const noexcept {
        return !sweeping() && std::none_of(nodes_.begin(), nodes_.end(), [](auto const& entry) {
            return entry.second.lifecycle.state() == RefMachine::State::Retiring;
        }) && std::none_of(owners_.begin(), owners_.end(), [](auto const& entry) {
            return entry.first.kind == OwnerKind::preview;
        });
    }
    [[nodiscard]] Code close() noexcept {
        if (closed())
            return Code::ok;
        if (!can_close())
            return Code::busy;
        if (!lifecycle_.dispatch<LedgerMachine::Event::Close>())
            return Code::stale;
        nodes_.clear();
        owners_.clear();
        pending_.clear();
        return Code::ok;
    }
    [[nodiscard]] Status disable() noexcept {
        if (conservative())
            return {Code::ok, true};
        return {lifecycle_.dispatch<LedgerMachine::Event::Disable>() ? Code::ok : Code::closed,
                true};
    }
    [[nodiscard]] Receipt<std::optional<SweepPlan>> begin_sweep() {
        if (!can_close())
            return {Code::busy};
        if (conservative())
            return {Code::ok, {}};
        if (closed())
            return {Code::closed};
        if (!next_sweep_)
            return {Code::overflow};
        SweepPlan plan{SweepNumber{next_sweep_}, root_, {}};
        for (auto const& [id, _] : nodes_)
            plan.retained.insert(id);
        if (!lifecycle_.dispatch<LedgerMachine::Event::BeginSweep>())
            return {Code::stale};
        sweep_ = SweepNumber{next_sweep_++};
        return {Code::ok, std::move(plan)};
    }
    [[nodiscard]] Status finish_sweep(SweepNumber number) noexcept {
        if (!sweeping() || !number.value || sweep_ != number)
            return {Code::stale};
        if (!lifecycle_.dispatch<LedgerMachine::Event::EndSweep>())
            return {Code::stale};
        sweep_ = {};
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<PreviewAccess> preview_pin(Ref requested) {
        if (sweeping())
            return {Code::busy};
        auto found = nodes_.find(requested.id);
        if (found == nodes_.end())
            return {Code::stale};
        if (found->second.lifecycle.state() != RefMachine::State::Live)
            return {Code::retiring};
        if (!same_content(found->second.ref, requested))
            return {Code::conflict};
        if (!next_loan_)
            return {Code::overflow};
        OwnerKey loan{OwnerKind::preview, identity_ + ":" + std::to_string(next_loan_++), {}};
        PreviewAccess access{root_, found->second.ref, loan};
        owners_.emplace(std::move(loan), Ids{requested.id});
        return {Code::ok, std::move(access)};
    }
    [[nodiscard]] Status preview_release(OwnerKey loan) noexcept {
        if (loan.kind != OwnerKind::preview)
            return {Code::invalid};
        auto found = owners_.find(loan);
        if (found == owners_.end() || found->second.size() != 1)
            return {Code::stale};
        auto released = owners_.extract(found);
        auto const& id = *released.mapped().begin();
        bool owned = std::any_of(owners_.begin(), owners_.end(),
                                 [&](auto const& owner) { return owner.second.contains(id); }) ||
                     std::any_of(pending_.begin(), pending_.end(),
                                 [&](auto const& pending) { return pending.second.contains(id); });
        return {Code::ok, !owned && !conservative()};
    }
    [[nodiscard]] Status own(OwnerUpdate update, bool recovered = false) {
        Transfer batch;
        batch.successors.push_back(std::move(update));
        return transfer(std::move(batch), recovered);
    }
    [[nodiscard]] Status transfer(Transfer update, bool recovered = false) {
        PreparedRefs refs{{}, {}, next_order_};
        Owners successors;
        for (auto& item : update.successors) {
            if (!valid_owner(item.owner) || successors.contains(item.owner))
                return {Code::invalid};
            Ids ids;
            for (auto& ref : item.refs) {
                ids.insert(ref.id);
                auto code = stage(refs, std::move(ref), recovered);
                if (code != Code::ok)
                    return {code};
            }
            successors.emplace(std::move(item.owner), std::move(ids));
        }
        for (auto const& owner : update.retire)
            if (!valid_owner(owner) || successors.contains(owner))
                return {Code::invalid};
        if (auto code = commit(std::move(refs)); code != Code::ok)
            return {code};
        install_owners(std::move(successors));
        for (auto const& owner : update.retire)
            owners_.erase(owner);
        return {Code::ok, true};
    }
    [[nodiscard]] Status extend_owner(OwnerUpdate update) {
        if (!valid_owner(update.owner) || update.owner.kind != OwnerKind::named)
            return {Code::invalid};
        PreparedRefs refs{{}, {}, next_order_};
        auto existing = owners_.find(update.owner);
        Ids ids = existing == owners_.end() ? Ids{} : existing->second;
        for (auto& ref : update.refs) {
            ids.insert(ref.id);
            auto code = stage(refs, std::move(ref));
            if (code != Code::ok)
                return {code};
        }
        Owners replacement;
        replacement.emplace(std::move(update.owner), std::move(ids));
        if (auto code = commit(std::move(refs)); code != Code::ok)
            return {code};
        install_owners(std::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Status retain(PendingUpdate update, bool capture = false) {
        PreparedRefs refs{{}, {}, next_order_};
        if (capture && (update.refs.size() != 1 || nodes_.contains(update.refs.front().id)))
            return {Code::conflict};
        auto existing = pending_.find(update.key);
        Ids ids = existing == pending_.end() ? Ids{} : existing->second;
        for (auto& ref : update.refs) {
            ids.insert(ref.id);
            auto code = stage(refs, std::move(ref), capture);
            if (code != Code::ok)
                return {code};
        }
        Pending prepared;
        prepared.emplace(update.key, std::move(ids));
        if (auto code = commit(std::move(refs)); code != Code::ok)
            return {code};
        pending_.erase(update.key);
        pending_.insert(prepared.extract(prepared.begin()));
        return {Code::ok, true};
    }
    [[nodiscard]] Status release(OwnerKey owner) noexcept {
        owners_.erase(owner);
        return {Code::ok, true};
    }
    [[nodiscard]] Status finish_delivery(PendingKey key) noexcept {
        pending_.erase(key);
        return {Code::ok, true};
    }
    [[nodiscard]] Status finish_refs(std::vector<std::string> ids) noexcept {
        for (auto it = pending_.begin(); it != pending_.end();) {
            for (auto const& id : ids)
                it->second.erase(id);
            if (it->second.empty())
                it = pending_.erase(it);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status pin_history(PinRequest q) {
        Ids ids;
        for (auto const& [owner, owned] : owners_)
            if (owner.kind == OwnerKind::history && owner.scope == q.history)
                ids.insert(owned.begin(), owned.end());
        Owners replacement;
        replacement.emplace(request(std::move(q.turn)), std::move(ids));
        install_owners(std::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<OwnerKey> lease_request(std::string turn) {
        if (!next_loan_)
            return {Code::overflow};
        auto existing = owners_.find(request(std::move(turn)));
        OwnerKey owner{OwnerKind::loan, identity_ + ":" + std::to_string(next_loan_++), {}};
        if (existing != owners_.end()) {
            Owners replacement;
            replacement.emplace(owner, existing->second);
            install_owners(std::move(replacement));
        }
        return {Code::ok, std::move(owner)};
    }
    [[nodiscard]] Status finish_turn(std::string turn) noexcept {
        return release(request(std::move(turn)));
    }
    [[nodiscard]] Status drop_history(std::string const& id) noexcept {
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::history && it->first.scope == id)
                it = owners_.erase(it);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status detach_histories() noexcept {
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::history)
                it = owners_.erase(it);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status reset_transient() noexcept {
        pending_.clear();
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::request || it->first.kind == OwnerKind::restore)
                it = owners_.erase(it);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status discard_pending() noexcept {
        pending_.clear();
        return {Code::ok, true};
    }
    [[nodiscard]] Status restore(std::vector<Ref> incoming) {
        // Repeat the path guard at installation, including the final-entry
        // symlink check. The detached preflight is not an installation permit.
        auto admitted = validate_restore_references(incoming);
        if (admitted.code != Code::ok)
            return admitted;
        PreparedRefs refs{{}, {}, next_order_};
        Ids ids;
        for (auto& ref : incoming) {
            ids.insert(ref.id);
            auto code = stage(refs, std::move(ref), true);
            if (code != Code::ok)
                return {code};
        }
        Owners replacement;
        replacement.emplace(restoring(), std::move(ids));
        if (auto code = commit(std::move(refs)); code != Code::ok)
            return {code};
        pending_.clear();
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::request)
                it = owners_.erase(it);
            else
                ++it;
        }
        install_owners(std::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Status finish_restore() noexcept {
        return release(restoring());
    }
    [[nodiscard]] Receipt<std::optional<Ref>> lookup(std::string const& path) const {
        if (!path.starts_with(root_ + "/") || path.size() != root_.size() + 1 + 32 + 4)
            return {Code::ok, {}};
        auto found = nodes_.find(path.substr(root_.size() + 1, 32));
        if (found == nodes_.end() || found->second.ref.path != path ||
            found->second.lifecycle.state() != RefMachine::State::Live)
            return {Code::ok, {}};
        return {Code::ok, found->second.ref};
    }
    [[nodiscard]] Receipt<std::vector<Ref>> references() const {
        std::vector<std::pair<std::uint64_t, Ref>> ordered;
        ordered.reserve(nodes_.size());
        for (auto const& [_, node] : nodes_)
            if (node.lifecycle.state() == RefMachine::State::Live)
                ordered.emplace_back(node.order, node.ref);
        std::sort(ordered.begin(), ordered.end(),
                  [](auto const& a, auto const& b) { return a.first < b.first; });
        std::vector<Ref> refs;
        refs.reserve(ordered.size());
        for (auto& entry : ordered)
            refs.push_back(std::move(entry.second));
        return {Code::ok, std::move(refs)};
    }
    [[nodiscard]] Receipt<bool> reclamation_disabled() const noexcept {
        return {Code::ok, conservative()};
    }
    [[nodiscard]] Receipt<std::vector<Claim>> claim_reap() {
        if (conservative())
            return {Code::ok, {}};
        Ids live;
        for (auto const& [_, ids] : owners_)
            live.insert(ids.begin(), ids.end());
        for (auto const& [_, ids] : pending_)
            live.insert(ids.begin(), ids.end());
        std::vector<Claim> claims;
        auto next = next_claim_;
        for (auto const& [id, node] : nodes_)
            if (node.lifecycle.state() == RefMachine::State::Live && !live.contains(id)) {
                if (!next)
                    return {Code::overflow, {}};
                claims.push_back({ClaimNumber{next++}, node.ref});
            }
        for (auto const& claim : claims) {
            auto found = nodes_.find(claim.ref.id);
            if (found == nodes_.end())
                return {Code::stale, {}};
            auto& node = found->second;
            if (!node.lifecycle.dispatch<RefMachine::Event::Claim>()) {
                // No claim result escapes if preparation cannot publish all tickets.
                for (auto const& previous : claims) {
                    auto prior = nodes_.find(previous.ref.id);
                    if (prior == nodes_.end())
                        return {Code::stale, {}};
                    auto& staged = prior->second;
                    if (staged.claim == previous.ticket) {
                        if (!staged.lifecycle.dispatch<RefMachine::Event::Retry>())
                            return {Code::stale, {}};
                        staged.claim = {};
                    }
                }
                return {Code::stale, {}};
            }
            node.claim = claim.ticket;
        }
        next_claim_ = next;
        return {Code::ok, std::move(claims)};
    }
    [[nodiscard]] Status settle(Settlement result) noexcept {
        auto found = nodes_.find(result.id);
        if (found == nodes_.end() || !result.ticket.value || found->second.claim != result.ticket ||
            found->second.lifecycle.state() != RefMachine::State::Retiring)
            return {Code::stale};
        if (result.removed) {
            if (!found->second.lifecycle.dispatch<RefMachine::Event::Finish>())
                return {Code::stale};
            nodes_.erase(found);
        } else {
            if (!found->second.lifecycle.dispatch<RefMachine::Event::Retry>())
                return {Code::stale};
            found->second.claim = {};
        }
        return {Code::ok, true};
    }
};
// One closed command sum at the Portal boundary. The native visitor selects
// the access mode from the command type, not an untyped runtime callback.
struct Own {
    OwnerUpdate value;
};
struct TransferOwners {
    Transfer value;
};
struct Retain {
    PendingUpdate value;
};
struct Release {
    OwnerKey owner;
};
struct FinishDelivery {
    PendingKey key;
};
struct FinishRefs {
    std::vector<std::string> ids;
};
struct PinHistory {
    PinRequest value;
};
struct LoanRequest {
    std::string turn;
};
struct FinishTurn {
    std::string turn;
};
struct DropHistory {
    std::string id;
};
struct DetachHistories {};
struct ResetTransient {};
struct DiscardPending {};
struct Restore {
    std::vector<Ref> refs;
};
struct FinishRestore {};
struct Disable {};
struct Lookup {
    std::string path;
};
struct References {};
struct ClaimReap {};
struct Settle {
    Settlement value;
};
struct IsConservative {};
struct PublishCapture {
    PendingUpdate value;
};
struct RecoverOwner {
    OwnerUpdate value;
};
struct ExtendOwner {
    OwnerUpdate value;
};
struct ValidateHistoryReferences {
    std::vector<Ref> refs;
};
struct ValidateRestoreReferences {
    std::vector<Ref> refs;
};
using Command =
    std::variant<Own, TransferOwners, Retain, Release, FinishDelivery, FinishRefs, PinHistory,
                 LoanRequest, FinishTurn, DropHistory, DetachHistories, ResetTransient,
                 DiscardPending, Restore, FinishRestore, Disable, Lookup, References, ClaimReap,
                 Settle, IsConservative, PublishCapture, RecoverOwner, ExtendOwner,
                 ValidateHistoryReferences, ValidateRestoreReferences>;
using ResponseValue = std::variant<std::monostate, bool, std::optional<Ref>, std::vector<Ref>,
                                   OwnerKey, std::vector<Claim>>;
struct Response {
    Code code;
    ResponseValue value{};
};
template <class T> Response box(Receipt<T> receipt) {
    if (receipt.code != Code::ok)
        return {receipt.code, {}};
    return {receipt.code, ResponseValue{std::move(receipt.value)}};
}
inline Response execute_read(Ledger const& ledger, Lookup q) {
    return box(ledger.lookup(q.path));
}
inline Response execute_read(Ledger const& ledger, References) {
    return box(ledger.references());
}
inline Response execute_read(Ledger const& ledger, IsConservative) {
    return box(ledger.reclamation_disabled());
}
inline Response execute_read(Ledger const& ledger, ValidateHistoryReferences q) {
    return box(ledger.validate_history_references(q.refs));
}
inline Response execute_read(Ledger const& ledger, ValidateRestoreReferences q) {
    return box(ledger.validate_restore_references(q.refs));
}
inline Response execute_write(Ledger& ledger, Own q) {
    if (q.value.owner.kind != OwnerKind::named)
        return {Code::invalid};
    return box(ledger.own(std::move(q.value)));
}
inline Response execute_write(Ledger& ledger, TransferOwners q) {
    auto valid =
        std::all_of(q.value.successors.begin(), q.value.successors.end(),
                    [](auto const& item) { return item.owner.kind == OwnerKind::history; }) &&
        std::all_of(q.value.retire.begin(), q.value.retire.end(),
                    [](auto const& owner) { return owner.kind == OwnerKind::history; });
    auto result = valid ? ledger.transfer(std::move(q.value)) : Status{Code::invalid};
    if (result.code != Code::ok) {
        auto disabled = ledger.disable();
        if (disabled.code != Code::ok)
            return box(disabled);
    }
    return box(result);
}
inline Response execute_write(Ledger& ledger, Retain q) {
    return box(ledger.retain(std::move(q.value)));
}
inline Response execute_write(Ledger& ledger, Release q) {
    if (q.owner.kind != OwnerKind::named && q.owner.kind != OwnerKind::loan)
        return {Code::invalid};
    return box(ledger.release(std::move(q.owner)));
}
inline Response execute_write(Ledger& ledger, FinishDelivery q) {
    return box(ledger.finish_delivery(std::move(q.key)));
}
inline Response execute_write(Ledger& ledger, FinishRefs q) {
    return box(ledger.finish_refs(std::move(q.ids)));
}
inline Response execute_write(Ledger& ledger, PinHistory q) {
    return box(ledger.pin_history(std::move(q.value)));
}
inline Response execute_write(Ledger& ledger, LoanRequest q) {
    return box(ledger.lease_request(std::move(q.turn)));
}
inline Response execute_write(Ledger& ledger, FinishTurn q) {
    return box(ledger.finish_turn(std::move(q.turn)));
}
inline Response execute_write(Ledger& ledger, DropHistory q) {
    return box(ledger.drop_history(q.id));
}
inline Response execute_write(Ledger& ledger, DetachHistories) {
    return box(ledger.detach_histories());
}
inline Response execute_write(Ledger& ledger, ResetTransient) {
    return box(ledger.reset_transient());
}
inline Response execute_write(Ledger& ledger, DiscardPending) {
    return box(ledger.discard_pending());
}
inline Response execute_write(Ledger& ledger, Restore q) {
    return box(ledger.restore(std::move(q.refs)));
}
inline Response execute_write(Ledger& ledger, FinishRestore) {
    return box(ledger.finish_restore());
}
inline Response execute_write(Ledger& ledger, Disable) {
    return box(ledger.disable());
}
inline Response execute_write(Ledger& ledger, ClaimReap) {
    return box(ledger.claim_reap());
}
inline Response execute_write(Ledger& ledger, Settle q) {
    return box(ledger.settle(std::move(q.value)));
}
inline Response execute_write(Ledger& ledger, PublishCapture q) {
    return box(ledger.retain(std::move(q.value), true));
}
inline Response execute_write(Ledger& ledger, RecoverOwner q) {
    if (q.value.owner.kind != OwnerKind::named)
        return {Code::invalid};
    return box(ledger.own(std::move(q.value), true));
}
inline Response execute_write(Ledger& ledger, ExtendOwner q) {
    return box(ledger.extend_owner(std::move(q.value)));
}
class Pool {
    std::uint64_t next_ = 1;
    std::map<LedgerNumber, std::unique_ptr<OwnerCell<Ledger>>> ledgers_;

  public:
    [[nodiscard]] Receipt<LedgerNumber> create(std::string root) {
        if (root.empty() || root.back() == '/')
            return {Code::invalid};
        if (!next_)
            return {Code::overflow};
        auto number = LedgerNumber{next_++};
        ledgers_.emplace(number, std::make_unique<OwnerCell<Ledger>>(std::move(root),
                                                                     std::to_string(number.value)));
        return {Code::ok, number};
    }
    [[nodiscard]] Receipt<std::string> location(LedgerNumber id) const {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return {Code::ok,
                found->second->read([](Ledger const& ledger) { return ledger.location(); })};
    }
    [[nodiscard]] Receipt<std::string> capture_location(LedgerNumber id) const {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->read([](Ledger const& ledger) -> Receipt<std::string> {
            if (ledger.sweeping())
                return {Code::busy};
            return {Code::ok, ledger.location()};
        });
    }
    [[nodiscard]] Receipt<std::optional<SweepPlan>> begin_sweep(LedgerNumber id) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->write([](Ledger& ledger) { return ledger.begin_sweep(); });
    }
    [[nodiscard]] Status finish_sweep(LedgerNumber id, SweepNumber number) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->write(
            [number](Ledger& ledger) { return ledger.finish_sweep(number); });
    }
    [[nodiscard]] Receipt<PreviewAccess> preview_pin(LedgerNumber id, Ref ref) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->write([ref = std::move(ref)](Ledger& ledger) mutable {
            return ledger.preview_pin(std::move(ref));
        });
    }
    [[nodiscard]] Status preview_release(LedgerNumber id, OwnerKey loan) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->write([loan = std::move(loan)](Ledger& ledger) mutable {
            return ledger.preview_release(std::move(loan));
        });
    }
    [[nodiscard]] Response apply(LedgerNumber id, Command command) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed, {}};
        return std::visit(
            [&](auto value) -> Response {
                using T = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::is_same_v<T, Lookup> || std::is_same_v<T, References> ||
                              std::is_same_v<T, IsConservative> ||
                              std::is_same_v<T, ValidateHistoryReferences> ||
                              std::is_same_v<T, ValidateRestoreReferences>)
                    return found->second->read(
                        [value = std::move(value)](Ledger const& ledger) mutable {
                            return execute_read(ledger, std::move(value));
                        });
                else
                    return found->second->write(
                        [value = std::move(value)](Ledger& ledger) mutable -> Response {
                            if (ledger.sweeping() && !std::is_same_v<T, Disable>)
                                return {Code::busy};
                            return execute_write(ledger, std::move(value));
                        });
            },
            std::move(command));
    }
    [[nodiscard]] Status retire(LedgerNumber id) noexcept {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        auto code = found->second->write([](Ledger& ledger) { return ledger.close(); });
        if (code == Code::ok)
            ledgers_.erase(found);
        return {code, code == Code::ok};
    }
    [[nodiscard]] Code close_all() noexcept {
        for (auto const& [_, cell] : ledgers_)
            if (!cell->read([](Ledger const& ledger) { return ledger.can_close(); }))
                return Code::busy;
        for (auto& [_, cell] : ledgers_)
            if (auto code = cell->write([](Ledger& ledger) { return ledger.close(); });
                code != Code::ok)
                return code;
        ledgers_.clear();
        return Code::ok;
    }
};
}
