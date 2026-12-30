#include <thread>
#include "history_cut.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "History cut driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::history;
void check(bool v) {
    if (!v) {
        std::cerr << "history cut contract failed\n";
        std::abort();
    }
}
void current(CutAuthority const& a, OwnerStamp const& expected) {
    auto r = a.read();
    check(r.status == Status::ok && r.stamp == expected);
}
int main() {
    OwnerStamp initial{"inc", "cut", 0, 0, 0, 0};
    CutAuthority owner(initial);
    OwnerStamp first{"inc", "first", 0, 2, 1, 0};
    auto change = owner.prepare(Change::promote, &initial, first);
    check(change.status == Status::ok);
    current(owner, initial);
    check(owner.prepare(Change::promote, &initial, first).status == Status::busy);
    check(owner.publish({change.ticket.value + 1}).status == Status::wrong_ticket);
    current(owner, initial);
    check(owner.abort(change.ticket) == Status::ok);
    check(owner.publish(change.ticket).status == Status::wrong_ticket);
    current(owner, initial);
    auto next = owner.prepare(Change::promote, &initial, first);
    check(next.status == Status::ok && next.ticket != change.ticket);
    check(owner.publish(next.ticket).status == Status::ok);
    current(owner, first);
    check(owner.prepare(Change::promote, &initial, first).status == Status::stale);
    check(owner.prepare(Change::promote, &first, first).status == Status::invalid);
    OwnerStamp installed{"inc", "installed", 1, 0, 2, 1};
    check(owner.prepare(Change::install, &first, installed).status == Status::stale);
    check(owner.open_run("run", &first) == Status::ok);
    check(owner.open_run("run", &first) == Status::duplicate_run);
    check(owner.open_run("other", &first) == Status::busy);
    check(owner.read_run("run").run->phase == RunPhase::running);
    check(owner.prepare(Change::install, &first, installed, "run").status == Status::invalid);
    check(owner.prepare(Change::restore, &first, initial).status == Status::busy);
    check(owner.ready_run("run", "candidate") == Status::ok);
    check(owner.ready_run("run", "another") == Status::candidate_conflict);
    check(owner.prepare(Change::install, &first, installed, "run", "another").status ==
          Status::candidate_conflict);
    auto loses = owner.prepare(Change::install, &first, installed, "run", "candidate");
    check(loses.status == Status::ok);
    check(owner.read_run("run").run->phase == RunPhase::ready);
    check(owner.close_run("run", true) == Status::ok);
    check(owner.check_publish(loses.ticket) == Status::terminal_run);
    check(owner.publish(loses.ticket).status == Status::terminal_run);
    check(owner.open_run("next", &first) == Status::busy);
    check(owner.abort(loses.ticket) == Status::ok);
    current(owner, first);
    check(owner.close_run("run", false) == Status::terminal_run);
    check(owner.read_run("run").run->phase == RunPhase::cancelled);
    check(owner.open_run("next", &first) == Status::ok);
    check(owner.ready_run("next", "c2") == Status::ok);
    auto install = owner.prepare(Change::install, &first, installed, "next", "c2");
    check(install.status == Status::ok);
    check(owner.publish(install.ticket).status == Status::ok);
    current(owner, installed);
    auto result = owner.read_run("next");
    check(result.status == Status::ok && result.run->phase == RunPhase::committed &&
          result.run->committed_revision == 2 && result.run->candidate_id == "c2");
    check(owner.close_run("next", true) == Status::terminal_run);
    check(owner.open_run("failed", &installed) == Status::ok);
    check(owner.close_run("failed", false) == Status::ok);
    check(owner.read_run("failed").run->phase == RunPhase::failed);
    check(owner.open_run("reset-active", &installed) == Status::ok);
    check(owner.ready_run("reset-active", "reset-cand") == Status::ok);
    OwnerStamp reset{"next-inc", "reset", 0, 0, 0, 0};
    auto r = owner.prepare(Change::reset, &installed, reset);
    check(r.status == Status::ok);
    auto reset_result = owner.publish(r.ticket);
    check(reset_result.status == Status::ok &&
          reset_result.reset_run->phase == RunPhase::cancelled &&
          reset_result.reset_run->candidate_id == "reset-cand");
    check(owner.read_run("next").status == Status::stale);
    check(owner.read_run("reset-active").status == Status::stale);
    check(owner.open_run("run", &installed) == Status::stale);
    current(owner, reset);
    check(owner.prepare(Change::promote, &installed, first).status == Status::stale);
    OwnerStamp restored{"saved", "saved-cut", 3, 1, 42, 8};
    auto restore = owner.prepare(Change::restore, &reset, restored);
    check(restore.status == Status::ok && owner.publish(restore.ticket).status == Status::ok);
    current(owner, restored);
    // Explicit wrong-thread refusal; no mutable sharing.
    std::thread other([&] {
        check(owner.read().status == Status::wrong_owner);
        check(owner.open_run("foreign", &restored) == Status::wrong_owner);
        check(owner.read_run("run").status == Status::wrong_owner);
        check(owner.ready_run("run", "c") == Status::wrong_owner);
        check(owner.close_run("run", true) == Status::wrong_owner);
        check(owner.prepare(Change::restore, &restored, initial).status == Status::wrong_owner);
    });
    other.join();
    current(owner, restored);
    auto full = restored;
    full.revision = std::numeric_limits<std::uint64_t>::max();
    CutAuthority exhausted(full);
    auto overflow = full;
    overflow.revision = 0;
    overflow.whole += 1;
    overflow.cut_id = "overflow";
    check(exhausted.prepare(Change::promote, &full, overflow).status == Status::invalid);
    CutAuthority invalid({"", "", 0, 0, 0, 0});
    check(invalid.read().status == Status::invalid);
    std::cout << "history cut reservation and CAS passed\n";
}
