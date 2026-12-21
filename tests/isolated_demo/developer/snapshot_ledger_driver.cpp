#include "snapshot_ledger.hpp"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native snapshot ledger must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution::snapshots;
void check(bool ok) {
    if (!ok) {
        std::cerr << "snapshot ledger contract failed\n";
        std::abort();
    }
}
void restore_validation() {
    std::error_code error;
    auto path =
        (std::filesystem::temp_directory_path(error) / "pal-snapshot-restore-XXXXXX").string();
    check(!error && ::mkdtemp(path.data()));
    auto root = std::filesystem::canonical(path, error).string();
    check(!error);
    Pool pool;
    auto ledger = pool.create(root);
    check(ledger.code == Code::ok);
    auto run = [&](Command command) { return pool.apply(ledger.value, std::move(command)); };
    auto make = [&](char name) {
        auto id = std::string(32, name);
        return Ref{id, root + "/" + id + ".txt", "fixture-digest", 3, "fixture-origin", "full"};
    };
    auto keep = make('a'), missing = make('b'), bad = make('c');
    bad.path = root + "/unrelated.txt";
    check(run(ValidateRestoreReferences{{keep, missing}}).code == Code::ok);
    check(std::get<std::vector<Ref>>(run(References{}).value).empty());
    check(run(Restore{{keep, bad}}).code == Code::invalid);
    check(std::get<std::vector<Ref>>(run(References{}).value).empty());
    check(run(Restore{{keep}}).code == Code::ok);
    std::filesystem::create_symlink(root + "/fixture-note", missing.path, error);
    check(!error);
    check(run(ValidateRestoreReferences{{keep, missing}}).code == Code::invalid);
    check(run(Restore{{keep, missing}}).code == Code::invalid);
    auto refs = std::get<std::vector<Ref>>(run(References{}).value);
    check(refs.size() == 1 && refs.front().id == keep.id);
    check(pool.close_all() == Code::ok);
    std::filesystem::remove_all(path, error);
    check(!error);
}
int main() {
    restore_validation();
    Pool pool;
    auto ledger = pool.create("/snapshot");
    auto other = pool.create("/snapshot");
    check(ledger.code == Code::ok && ledger.value != other.value);
    auto run = [&](Command q) { return pool.apply(ledger.value, std::move(q)); };
    auto make_ref = [](char id) {
        auto key = std::string(32, id);
        return Ref{key, "/snapshot/" + key + ".txt", "digest", 42, "call", "full"};
    };
    auto keep = make_ref('a'), drop = make_ref('b'), unknown = make_ref('c');
    OwnerKey first{OwnerKind::history, "root", "first"},
        successor{OwnerKind::history, "root", "summary"},
        loan_owner{OwnerKind::named, "reader", {}};
    check(run(Own{{loan_owner, {unknown}}}).code == Code::stale);
    check(run(PublishCapture{{{"session", "call"}, {keep}}}).code == Code::ok);
    check(run(PublishCapture{{{"session", "call"}, {drop}}}).code == Code::ok);
    check(run(PublishCapture{{{"session", "call"}, {drop}}}).code == Code::conflict);
    check(run(TransferOwners{{{{first, {keep, drop}}}, {}}}).code == Code::ok);
    check(run(FinishDelivery{{"session", "call"}}).code == Code::ok);
    check(std::get<std::vector<Claim>>(run(ClaimReap{}).value).empty());
    check(run(TransferOwners{{{{successor, {keep}}}, {first}}}).code == Code::ok);
    auto claims = std::get<std::vector<Claim>>(run(ClaimReap{}).value);
    check(claims.size() == 1 && claims.front().ref.id == drop.id);
    auto claim = claims.front();
    check(pool.retire(ledger.value).code == Code::busy);
    check(run(Own{{loan_owner, {drop}}}).code == Code::retiring);
    check(run(Settle{{ClaimNumber{claim.ticket.value + 1}, drop.id, true}}).code == Code::stale);
    check(run(Settle{{claim.ticket, drop.id, false}}).code == Code::ok);
    check(run(Own{{loan_owner, {drop}}}).code == Code::ok);
    check(std::get<std::vector<Claim>>(run(ClaimReap{}).value).empty());
    check(run(Release{loan_owner}).code == Code::ok);
    auto second = std::get<std::vector<Claim>>(run(ClaimReap{}).value).front();
    check(second.ticket != claim.ticket);
    check(run(Settle{{claim.ticket, drop.id, true}}).code == Code::stale);
    check(run(Settle{{second.ticket, drop.id, true}}).code == Code::ok);
    check(run(Own{{loan_owner, {drop}}}).code == Code::stale);
    check(run(PinHistory{{"root", "request"}}).code == Code::ok);
    auto loan = std::get<OwnerKey>(run(LoanRequest{"request"}).value);
    auto foreign = std::get<OwnerKey>(pool.apply(other.value, LoanRequest{"request"}).value);
    check(loan != foreign);
    check(run(DropHistory{"root"}).code == Code::ok);
    check(run(FinishTurn{"request"}).code == Code::ok);
    check(std::get<std::vector<Claim>>(run(ClaimReap{}).value).empty());
    auto preview = pool.preview_pin(ledger.value, keep);
    check(preview.code == Code::ok);
    check(run(Release{loan}).code == Code::ok);
    check(run(Release{preview.value.loan}).code == Code::invalid);
    check(std::get<std::vector<Claim>>(run(ClaimReap{}).value).empty());
    check(pool.begin_sweep(ledger.value).code == Code::busy);
    check(pool.retire(ledger.value).code == Code::busy);
    auto unpinned = pool.preview_release(ledger.value, preview.value.loan);
    check(unpinned.code == Code::ok && unpinned.value);
    check(pool.preview_release(ledger.value, preview.value.loan).code == Code::stale);
    // A missed history transfer makes the owner conservative atomically.
    check(run(TransferOwners{{{{first, {unknown}}}, {}}}).code == Code::stale);
    check(std::get<bool>(run(IsConservative{}).value));
    check(std::get<std::vector<Claim>>(run(ClaimReap{}).value).empty());
    check(run(RecoverOwner{{loan_owner, {unknown}}}).code == Code::ok);
    check(run(Release{loan_owner}).code == Code::ok);
    auto sweep = pool.begin_sweep(other.value);
    check(sweep.code == Code::ok && sweep.value);
    check(pool.capture_location(other.value).code == Code::busy);
    check(pool.apply(other.value, Own{{loan_owner, {}}}).code == Code::busy);
    check(pool.apply(other.value, ClaimReap{}).code == Code::busy);
    check(pool.retire(other.value).code == Code::busy);
    check(pool.finish_sweep(other.value, SweepNumber{sweep.value->number.value + 1}).code ==
          Code::stale);
    check(pool.apply(other.value, Disable{}).code == Code::ok);
    check(pool.finish_sweep(other.value, sweep.value->number).code == Code::ok);
    check(!pool.begin_sweep(other.value).value);
    check(pool.close_all() == Code::ok);
    check(run(References{}).code == Code::closed);
    std::cout << "snapshot ownership, retirement tickets, and Lease scopes verified\n";
}
