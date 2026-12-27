#pragma once
#include "../include/pal_native/drain.hpp"
#include <span>
#include <string_view>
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
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
};
struct LedgerMachine final : jacquard::SnapshotLedgerPhase::Machine<LedgerMachine> {
    using Hooks = jacquard::overload<jacquard::no_hook, jacquard::allow_all>;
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
    friend auto operator<=>(LedgerNumber, LedgerNumber) = default;
};
struct ClaimNumber {
    std::uint64_t value = 0;
    friend auto operator<=>(ClaimNumber, ClaimNumber) = default;
};
struct Ref {
    std::string id, path, digest;
    std::uint64_t size;
    std::string origin, coverage;
    // Content and identity agree before publication. Only provenance changes.
    void refresh(Ref incoming) noexcept {
        origin.assign(std::exchange(incoming.origin, {}));
        coverage.assign(transfer::move(incoming).coverage);
    }
};
enum class OwnerKind { history = 1, request, named, loan, restore, preview };
struct OwnerKey {
    OwnerKind kind;
    std::string scope, turn;
    friend auto operator<=>(OwnerKey, OwnerKey) = default;
};
struct PreviewAccess {
    std::string root;
    Ref ref;
    OwnerKey loan;
};
struct PendingKey {
    std::string lifetime, call;
    friend auto operator<=>(PendingKey, PendingKey) = default;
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
    friend auto operator<=>(SweepNumber, SweepNumber) = default;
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
    return {Code::ok, ResponseValue{transfer::move(receipt).value}};
}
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
    [[nodiscard]] bool valid(Ref const* ref) const {
        return ref->id.size() == 32 &&
               std::all_of(
                   ref->id.begin(), ref->id.end(),
                   [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }) &&
               ref->path == root_ + "/" + ref->id + ".txt";
    }
    static bool same_content(Ref const* a, Ref const* b) noexcept {
        return a->id == b->id && a->path == b->path && a->digest == b->digest && a->size == b->size;
    }
    [[nodiscard]] Code stage(PreparedRefs* prepared, Ref ref, bool admit_new = false) const {
        if (!valid(&ref))
            return Code::invalid;
        auto current = nodes_.find(ref.id);
        if (current != nodes_.end()) {
            if (current->second.lifecycle.state() != RefMachine::State::Live)
                return Code::retiring;
            if (!same_content(&current->second.ref, &ref))
                return Code::conflict;
            auto key = ref.id;
            prepared->updates.insert_or_assign(transfer::move(key), transfer::move(ref));
            return Code::ok;
        }
        auto staged = prepared->new_nodes.find(ref.id);
        if (staged != prepared->new_nodes.end()) {
            if (!same_content(&staged->second.ref, &ref))
                return Code::conflict;
            staged->second.ref.refresh(transfer::move(ref));
            return Code::ok;
        }
        if (!admit_new)
            return Code::stale;
        if (!prepared->next_order)
            return Code::overflow;
        auto id = ref.id;
        prepared->new_nodes.emplace(transfer::move(id),
                                    Node{transfer::move(ref), {}, prepared->next_order++, {}});
        return Code::ok;
    }
    [[nodiscard]] Code commit(PreparedRefs prepared) noexcept {
        for (auto entry = prepared.updates.begin(); entry != prepared.updates.end(); ++entry)
            if (!nodes_.contains(entry->first))
                return Code::stale;
        for (auto entry = prepared.new_nodes.begin(); entry != prepared.new_nodes.end(); ++entry)
            if (nodes_.contains(entry->first))
                return Code::conflict;
        nodes_.merge(prepared.new_nodes);
        while (!prepared.updates.empty()) {
            auto updated = prepared.updates.extract(prepared.updates.begin());
            nodes_.find(updated.key())->second.ref.refresh(std::exchange(updated.mapped(), {}));
        }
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
        return {OwnerKind::request, transfer::move(turn), {}};
    }
    static OwnerKey restoring() {
        return {OwnerKind::restore, "restore", {}};
    }
    static bool valid_owner(OwnerKey const* owner) noexcept {
        switch (owner->kind) {
        case OwnerKind::history:
            return !owner->scope.empty() && !owner->turn.empty();
        case OwnerKind::request:
            return owner->turn.empty();
        case OwnerKind::named:
        case OwnerKind::loan:
        case OwnerKind::restore:
        case OwnerKind::preview:
            return !owner->scope.empty() && owner->turn.empty();
        }
        return false;
    }

  public:
    explicit Ledger(std::string root, std::string identity)
        : root_(transfer::move(root)), identity_(transfer::move(identity)) {}
    [[nodiscard]] std::string location() const {
        return root_;
    }
    // Path preflight on the snapshot owner. It does not grant file-read
    // authority or change ledger ownership.
    [[nodiscard]] Status validate_history_references(std::span<Ref const> refs) const noexcept {
        for (auto ref = refs.begin(); ref != refs.end(); ++ref) {
            if (!valid(&*ref))
                return {Code::invalid};
            struct stat info{};
            if (::lstat(ref->path.c_str(), &info) == 0) {
                if (S_ISLNK(info.st_mode))
                    return {Code::invalid};
            } else if (errno != ENOENT && errno != ENOTDIR && errno != ELOOP)
                return {Code::invalid};
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status validate_restore_references(std::span<Ref const> refs) const noexcept {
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
        if (sweeping())
            return false;
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it)
            if (it->second.lifecycle.state() == RefMachine::State::Retiring)
                return false;
        for (auto it = owners_.begin(); it != owners_.end(); ++it)
            if (it->first.kind == OwnerKind::preview)
                return false;
        return true;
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
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it)
            plan.retained.insert(it->first);
        if (!lifecycle_.dispatch<LedgerMachine::Event::BeginSweep>())
            return {Code::stale};
        sweep_.value = next_sweep_++;
        return {Code::ok, transfer::move(plan)};
    }
    [[nodiscard]] Status finish_sweep(SweepNumber number) noexcept {
        if (!sweeping() || !number.value || sweep_ != number)
            return {Code::stale};
        if (!lifecycle_.dispatch<LedgerMachine::Event::EndSweep>())
            return {Code::stale};
        sweep_.value = 0;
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
        if (!same_content(&found->second.ref, &requested))
            return {Code::conflict};
        if (!next_loan_)
            return {Code::overflow};
        OwnerKey loan{OwnerKind::preview, identity_ + ":" + std::to_string(next_loan_++), {}};
        PreviewAccess access{root_, found->second.ref, loan};
        owners_.emplace(transfer::move(loan), Ids{requested.id});
        return {Code::ok, transfer::move(access)};
    }
    [[nodiscard]] Status preview_release(OwnerKey loan) noexcept {
        if (loan.kind != OwnerKind::preview)
            return {Code::invalid};
        auto found = owners_.find(loan);
        if (found == owners_.end() || found->second.size() != 1)
            return {Code::stale};
        auto released = owners_.extract(found);
        auto id = std::string_view(*released.mapped().begin());
        for (auto it = owners_.begin(); it != owners_.end(); ++it)
            if (it->second.contains(id))
                return {Code::ok, false};
        for (auto it = pending_.begin(); it != pending_.end(); ++it)
            if (it->second.contains(id))
                return {Code::ok, false};
        return {Code::ok, !conservative()};
    }
    [[nodiscard]] Status own(OwnerUpdate update, bool recovered = false) {
        Transfer batch;
        batch.successors.push_back(transfer::move(update));
        return transfer(transfer::move(batch), recovered);
    }
    [[nodiscard]] Status transfer(Transfer update, bool recovered = false) {
        PreparedRefs refs{{}, {}, next_order_};
        Owners successors;
        for (auto item : transfer::Drain{std::exchange(update.successors, {})}) {
            if (!valid_owner(&item.owner) || successors.contains(item.owner))
                return {Code::invalid};
            Ids ids;
            for (auto ref : transfer::Drain{std::exchange(item.refs, {})}) {
                ids.insert(ref.id);
                auto code = stage(&refs, transfer::move(ref), recovered);
                if (code != Code::ok)
                    return {code};
            }
            successors.emplace(transfer::move(item).owner, transfer::move(ids));
        }
        for (auto owner = update.retire.begin(); owner != update.retire.end(); ++owner)
            if (!valid_owner(&*owner) || successors.contains(*owner))
                return {Code::invalid};
        if (auto code = commit(transfer::move(refs)); code != Code::ok)
            return {code};
        install_owners(transfer::move(successors));
        for (auto owner = update.retire.begin(); owner != update.retire.end(); ++owner)
            owners_.erase(*owner);
        return {Code::ok, true};
    }
    [[nodiscard]] Status extend_owner(OwnerUpdate update) {
        if (!valid_owner(&update.owner) || update.owner.kind != OwnerKind::named)
            return {Code::invalid};
        PreparedRefs refs{{}, {}, next_order_};
        auto existing = owners_.find(update.owner);
        Ids ids = existing == owners_.end() ? Ids{} : existing->second;
        for (auto ref : transfer::Drain{std::exchange(update.refs, {})}) {
            ids.insert(ref.id);
            auto code = stage(&refs, transfer::move(ref));
            if (code != Code::ok)
                return {code};
        }
        Owners replacement;
        replacement.emplace(transfer::move(update).owner, transfer::move(ids));
        if (auto code = commit(transfer::move(refs)); code != Code::ok)
            return {code};
        install_owners(transfer::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Status retain(PendingUpdate update, bool capture = false) {
        PreparedRefs refs{{}, {}, next_order_};
        if (capture && (update.refs.size() != 1 || nodes_.contains(update.refs.front().id)))
            return {Code::conflict};
        auto existing = pending_.find(update.key);
        Ids ids = existing == pending_.end() ? Ids{} : existing->second;
        for (auto ref : transfer::Drain{std::exchange(update.refs, {})}) {
            ids.insert(ref.id);
            auto code = stage(&refs, transfer::move(ref), capture);
            if (code != Code::ok)
                return {code};
        }
        Pending prepared;
        prepared.emplace(update.key, transfer::move(ids));
        if (auto code = commit(transfer::move(refs)); code != Code::ok)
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
            for (auto id = ids.begin(); id != ids.end(); ++id)
                it->second.erase(*id);
            if (it->second.empty())
                pending_.erase(it++);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status pin_history(PinRequest q) {
        Ids ids;
        for (auto it = owners_.begin(); it != owners_.end(); ++it)
            if (it->first.kind == OwnerKind::history && it->first.scope == q.history)
                ids.insert(it->second.begin(), it->second.end());
        Owners replacement;
        replacement.emplace(request(transfer::move(q).turn), transfer::move(ids));
        install_owners(transfer::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Receipt<OwnerKey> lease_request(std::string turn) {
        if (!next_loan_)
            return {Code::overflow};
        auto existing = owners_.find(request(transfer::move(turn)));
        OwnerKey owner{OwnerKind::loan, identity_ + ":" + std::to_string(next_loan_++), {}};
        if (existing != owners_.end()) {
            Owners replacement;
            replacement.emplace(owner, existing->second);
            install_owners(transfer::move(replacement));
        }
        return {Code::ok, transfer::move(owner)};
    }
    [[nodiscard]] Status finish_turn(std::string turn) noexcept {
        return release(request(transfer::move(turn)));
    }
    [[nodiscard]] Status drop_history(std::string_view id) noexcept {
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::history && it->first.scope == id)
                owners_.erase(it++);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status detach_histories() noexcept {
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::history)
                owners_.erase(it++);
            else
                ++it;
        }
        return {Code::ok, true};
    }
    [[nodiscard]] Status reset_transient() noexcept {
        pending_.clear();
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::request || it->first.kind == OwnerKind::restore)
                owners_.erase(it++);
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
        for (auto ref : transfer::Drain{transfer::move(incoming)}) {
            ids.insert(ref.id);
            auto code = stage(&refs, transfer::move(ref), true);
            if (code != Code::ok)
                return {code};
        }
        Owners replacement;
        replacement.emplace(restoring(), transfer::move(ids));
        if (auto code = commit(transfer::move(refs)); code != Code::ok)
            return {code};
        pending_.clear();
        for (auto it = owners_.begin(); it != owners_.end();) {
            if (it->first.kind == OwnerKind::request)
                owners_.erase(it++);
            else
                ++it;
        }
        install_owners(transfer::move(replacement));
        return {Code::ok, true};
    }
    [[nodiscard]] Status finish_restore() noexcept {
        return release(restoring());
    }
    [[nodiscard]] Receipt<std::optional<Ref>> lookup(std::string_view path) const {
        if (!path.starts_with(root_ + "/") || path.size() != root_.size() + 1 + 32 + 4)
            return {Code::ok, {}};
        auto found = nodes_.find(path.substr(root_.size() + 1, 32));
        if (found == nodes_.end() || found->second.ref.path != path ||
            found->second.lifecycle.state() != RefMachine::State::Live)
            return {Code::ok, {}};
        return {Code::ok, found->second.ref};
    }
    [[nodiscard]] Receipt<std::vector<Ref>> references() const {
        std::vector<Nodes::const_iterator> ordered;
        ordered.reserve(nodes_.size());
        for (auto node = nodes_.begin(); node != nodes_.end(); ++node)
            if (node->second.lifecycle.state() == RefMachine::State::Live)
                ordered.push_back(node);
        std::ranges::sort(ordered, {},
                          [](Nodes::const_iterator node) { return node->second.order; });
        std::vector<Ref> refs;
        refs.reserve(ordered.size());
        for (std::size_t i = 0; i < ordered.size(); ++i)
            refs.push_back(ordered[i]->second.ref);
        return {Code::ok, transfer::move(refs)};
    }
    [[nodiscard]] Receipt<bool> reclamation_disabled() const noexcept {
        return {Code::ok, conservative()};
    }
    [[nodiscard]] Receipt<std::vector<Claim>> claim_reap() {
        if (conservative())
            return {Code::ok, {}};
        Ids live;
        for (auto it = owners_.begin(); it != owners_.end(); ++it)
            live.insert(it->second.begin(), it->second.end());
        for (auto it = pending_.begin(); it != pending_.end(); ++it)
            live.insert(it->second.begin(), it->second.end());
        std::vector<Claim> claims;
        auto next = next_claim_;
        for (auto it = nodes_.begin(); it != nodes_.end(); ++it)
            if (it->second.lifecycle.state() == RefMachine::State::Live &&
                !live.contains(it->first)) {
                if (!next)
                    return {Code::overflow, {}};
                claims.push_back({ClaimNumber{next++}, it->second.ref});
            }
        for (auto claim = claims.begin(); claim != claims.end(); ++claim) {
            auto found = nodes_.find(claim->ref.id);
            if (found == nodes_.end())
                return {Code::stale, {}};
            auto* node = &found->second;
            if (!node->lifecycle.dispatch<RefMachine::Event::Claim>()) {
                // No claim result escapes if preparation cannot publish all tickets.
                for (auto previous = claims.begin(); previous != claims.end(); ++previous) {
                    auto prior = nodes_.find(previous->ref.id);
                    if (prior == nodes_.end())
                        return {Code::stale, {}};
                    auto* staged = &prior->second;
                    if (staged->claim == previous->ticket) {
                        if (!staged->lifecycle.dispatch<RefMachine::Event::Retry>())
                            return {Code::stale, {}};
                        staged->claim.value = 0;
                    }
                }
                return {Code::stale, {}};
            }
            node->claim.value = claim->ticket.value;
        }
        next_claim_ = next;
        return {Code::ok, transfer::move(claims)};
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
            found->second.claim.value = 0;
        }
        return {Code::ok, true};
    }

    [[nodiscard]] Receipt<std::string> capture_location() const {
        if (sweeping())
            return {Code::busy};
        return {Code::ok, location()};
    }
    Status apply(SweepNumber id) {
        return finish_sweep(id);
    }
    Receipt<PreviewAccess> apply(Ref ref) {
        return preview_pin(transfer::move(ref));
    }
    Status apply(OwnerKey key) {
        return preview_release(transfer::move(key));
    }
    template <class T> Response apply(T command) {
        if (sweeping() && !std::is_same_v<T, Disable>)
            return {Code::busy};
        return execute_write(transfer::move(command));
    }
    Response query(Lookup q) const {
        return box(lookup(q.path));
    }
    Response query(References) const {
        return box(references());
    }
    Response query(IsConservative) const {
        return box(reclamation_disabled());
    }
    Response query(ValidateHistoryReferences q) const {
        return box(validate_history_references(q.refs));
    }
    Response query(ValidateRestoreReferences q) const {
        return box(validate_restore_references(q.refs));
    }

  private:
    Response execute_write(Own q) {
        if (q.value.owner.kind != OwnerKind::named)
            return {Code::invalid};
        return box(own(transfer::move(q).value));
    }
    Response execute_write(TransferOwners q) {
        bool valid = true;
        for (auto it = q.value.successors.begin(); it != q.value.successors.end(); ++it)
            if (it->owner.kind != OwnerKind::history)
                valid = false;
        for (auto it = q.value.retire.begin(); it != q.value.retire.end(); ++it)
            if (it->kind != OwnerKind::history)
                valid = false;
        auto result = valid ? transfer(transfer::move(q).value) : Status{Code::invalid};
        if (result.code != Code::ok) {
            auto disabled = disable();
            if (disabled.code != Code::ok)
                return box(disabled);
        }
        return box(result);
    }
    Response execute_write(Retain q) {
        return box(retain(transfer::move(q).value));
    }
    Response execute_write(Release q) {
        if (q.owner.kind != OwnerKind::named && q.owner.kind != OwnerKind::loan)
            return {Code::invalid};
        return box(release(transfer::move(q).owner));
    }
    Response execute_write(FinishDelivery q) {
        return box(finish_delivery(transfer::move(q).key));
    }
    Response execute_write(FinishRefs q) {
        return box(finish_refs(transfer::move(q).ids));
    }
    Response execute_write(PinHistory q) {
        return box(pin_history(transfer::move(q).value));
    }
    Response execute_write(LoanRequest q) {
        return box(lease_request(transfer::move(q).turn));
    }
    Response execute_write(FinishTurn q) {
        return box(finish_turn(transfer::move(q).turn));
    }
    Response execute_write(DropHistory q) {
        return box(drop_history(q.id));
    }
    Response execute_write(DetachHistories) {
        return box(detach_histories());
    }
    Response execute_write(ResetTransient) {
        return box(reset_transient());
    }
    Response execute_write(DiscardPending) {
        return box(discard_pending());
    }
    Response execute_write(Restore q) {
        return box(restore(transfer::move(q).refs));
    }
    Response execute_write(FinishRestore) {
        return box(finish_restore());
    }
    Response execute_write(Disable) {
        return box(disable());
    }
    Response execute_write(ClaimReap) {
        return box(claim_reap());
    }
    Response execute_write(Settle q) {
        return box(settle(transfer::move(q).value));
    }
    Response execute_write(PublishCapture q) {
        return box(retain(transfer::move(q).value, true));
    }
    Response execute_write(RecoverOwner q) {
        if (q.value.owner.kind != OwnerKind::named)
            return {Code::invalid};
        return box(own(transfer::move(q).value, true));
    }
    Response execute_write(ExtendOwner q) {
        return box(extend_owner(transfer::move(q).value));
    }
};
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
        ledgers_.emplace(number, std::make_unique<OwnerCell<Ledger>>(transfer::move(root),
                                                                     std::to_string(number.value)));
        return {Code::ok, number};
    }
    [[nodiscard]] Receipt<std::string> location(LedgerNumber id) const {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return {Code::ok, found->second->read(std::mem_fn(&Ledger::location))};
    }
    [[nodiscard]] Receipt<std::string> capture_location(LedgerNumber id) const {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->read(std::mem_fn(&Ledger::capture_location));
    }
    [[nodiscard]] Receipt<std::optional<SweepPlan>> begin_sweep(LedgerNumber id) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->write(std::mem_fn(&Ledger::begin_sweep));
    }
    [[nodiscard]] Status finish_sweep(LedgerNumber id, SweepNumber number) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->apply(number);
    }
    [[nodiscard]] Receipt<PreviewAccess> preview_pin(LedgerNumber id, Ref ref) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->apply(transfer::move(ref));
    }
    [[nodiscard]] Status preview_release(LedgerNumber id, OwnerKey loan) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        return found->second->apply(transfer::move(loan));
    }
    [[nodiscard]] Response apply(LedgerNumber id, Command command) {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed, {}};
        return std::visit(
            [found](auto value) -> Response {
                using T = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::is_same_v<T, Lookup> || std::is_same_v<T, References> ||
                              std::is_same_v<T, IsConservative> ||
                              std::is_same_v<T, ValidateHistoryReferences> ||
                              std::is_same_v<T, ValidateRestoreReferences>)
                    return found->second->query(transfer::move(value));
                else
                    return found->second->apply(transfer::move(value));
            },
            transfer::move(command));
    }
    [[nodiscard]] Status retire(LedgerNumber id) noexcept {
        auto found = ledgers_.find(id);
        if (found == ledgers_.end())
            return {Code::closed};
        auto code = found->second->write(std::mem_fn(&Ledger::close));
        if (code == Code::ok)
            ledgers_.erase(found);
        return {code, code == Code::ok};
    }
    [[nodiscard]] Code close_all() noexcept {
        for (auto it = ledgers_.begin(); it != ledgers_.end(); ++it)
            if (!it->second->read(std::mem_fn(&Ledger::can_close)))
                return Code::busy;
        for (auto it = ledgers_.begin(); it != ledgers_.end(); ++it)
            if (auto code = it->second->write(std::mem_fn(&Ledger::close)); code != Code::ok)
                return code;
        ledgers_.clear();
        return Code::ok;
    }
};
}
