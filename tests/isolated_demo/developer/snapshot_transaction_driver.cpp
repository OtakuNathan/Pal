#include "snapshot_transaction.hpp"
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <thread>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error Snapshot transaction driver must be exception-disabled
#endif
using namespace pal::native_v1::persistence::snapshot_transaction;
void check(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << "snapshot transaction contract at " << where.line() << "\n";
        std::abort();
    }
}
Receipt receipt(Step step, Result result = Result::success, std::string diagnostic = {}) {
    return {step.action, step.ticket,          step.index, std::move(step.module),
            result,      std::move(diagnostic)};
}
int main() {
    Transaction restore({Mode::restore, {"a", "b", "c"}});
    check(restore.acknowledge({Action::prepare, 1, 0, "a", Result::success, {}}).code ==
          Code::stale);
    std::thread other([&] { check(restore.next().code == Code::wrong_owner); });
    other.join();
    std::uint64_t last = 0;
    for (auto action : {Action::prepare, Action::install, Action::finish}) {
        for (std::size_t i = 0; i < 3; ++i) {
            auto next = restore.next();
            check(next.code == Code::ok && next.action == action && next.index == i &&
                  next.ticket > last);
            auto duplicate = restore.next();
            check(duplicate.ticket == next.ticket && duplicate.module == next.module);
            auto wrong = receipt(next);
            wrong.module = "foreign";
            check(restore.acknowledge(std::move(wrong)).code == Code::stale);
            wrong = receipt(next);
            ++wrong.ticket;
            check(restore.acknowledge(std::move(wrong)).code == Code::stale);
            check(restore.acknowledge(receipt(next)).code == Code::ok);
            check(restore.acknowledge(receipt(next)).code == Code::stale);
            last = next.ticket;
        }
    }
    check(restore.next().action == Action::done);
    check(restore.next().action == Action::done);
    Transaction refused({Mode::restore, {"a", "b"}});
    auto first = refused.next();
    check(refused.acknowledge(receipt(first)).code == Code::ok);
    auto second = refused.next();
    check(second.action == Action::prepare);
    check(refused.acknowledge(receipt(second, Result::failed, "error")).code == Code::ok);
    auto terminal = refused.next();
    check(terminal.action == Action::failed &&
          terminal.failures == std::vector<std::string>{"b: error"});
    Transaction reset({Mode::reset, {"a", "b", "c"}});
    for (std::size_t i = 3; i > 0; --i) {
        auto next = reset.next();
        check(next.action == Action::reset && next.index == i - 1);
        auto outcome = reset.acknowledge(
            receipt(next, i == 2 ? Result::failed : Result::success, i == 2 ? "err" : ""));
        check(outcome.code == Code::ok && outcome.continue_after_failure == (i == 2));
    }
    terminal = reset.next();
    check(terminal.action == Action::failed &&
          terminal.failures == std::vector<std::string>{"b: err"});
    Transaction cancelled({Mode::reset, {"a", "b"}});
    check(!cancelled.acknowledge(receipt(cancelled.next(), Result::cancelled, "cancel"))
               .continue_after_failure);
    check(cancelled.next().action == Action::failed);
    for (auto mode : {Mode::capture, Mode::restore, Mode::reset}) {
        Transaction empty({mode, {}});
        check(empty.next().action == Action::done);
    }
    Transaction invalid({Mode::restore, {"a", "a"}});
    check(invalid.next().code == Code::invalid);
}
