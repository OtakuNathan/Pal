#include "lifecycle_lane.hpp"
#include <array>
#ifdef PAL_TEST_CONTROLLER_ALLOCATION
#include <atomic>
#include <cerrno>
static std::atomic<bool> refuse_allocation{false};
extern "C" int __real_posix_memalign(void**, std::size_t, std::size_t);
extern "C" int __wrap_posix_memalign(void** out, std::size_t align, std::size_t size) {
    if (refuse_allocation.exchange(false))
        return ENOMEM;
    return __real_posix_memalign(out, align, size);
}
#endif
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "Native snapshot capture driver must compile with exceptions disabled"
#endif
using namespace pal::native_v1::execution;
using namespace pal::native_v1::execution::snapshots;
using namespace pal::native_v1::execution::snapshots::files;
void check(bool value) {
    if (!value) {
        std::cerr << "snapshot FF capture contract failed\n";
        std::abort();
    }
}
int main() {
    std::array<char, 40> scratch{};
    std::snprintf(scratch.data(), scratch.size(), "/tmp/pal-capture-gate-XXXXXX");
    auto base = ::mkdtemp(scratch.data());
    check(base != nullptr);
    std::string root = std::string(base) + "/data/result-snapshots";
    // Direct slot conformance: a refused physical submission returns its
    // unique writer, and a stale work ticket cannot settle a later job.
    CapturePool pool;
    auto plan = pool.begin({1}, root, {{"slot", "probe"}, "full"});
    check(plan.code == CaptureCode::ok && plan.operation);
    auto opened = perform(std::move(*plan.operation));
    using FileResult = flux_foundry::result_t<Completion, FlowFailure>;
    auto stale =
        pool.settle(plan.number, WorkNumber{plan.ticket.value + 1},
                    FileResult(flux_foundry::value_tag, Completion{WorkExtent::completed}));
    check(stale.reply.code == CaptureCode::stale && !stale.release_lifetime);
    auto ready = pool.settle(plan.number, plan.ticket,
                             FileResult(flux_foundry::value_tag, std::move(opened)));
    check(ready.reply.active && !ready.release_lifetime);
    auto append = pool.take(plan.number, AppendBytes{"not written"});
    check(append.code == CaptureCode::ok && append.ticket != plan.ticket);
    check(pool.take(plan.number, Abandon{}).code == CaptureCode::busy);
    auto refused_job = refused(std::move(*append.operation), WorkExtent::not_submitted, UV_EINVAL);
    auto refused_join = pool.settle(plan.number, append.ticket,
                                    FileResult(flux_foundry::value_tag, std::move(refused_job)));
    check(refused_join.reply.code == CaptureCode::submission_refused && refused_join.reply.active);
    auto abort = pool.take(plan.number, Abandon{});
    check(abort.code == CaptureCode::ok && abort.ticket != append.ticket);
    auto old_join =
        pool.settle(plan.number, append.ticket,
                    FileResult(flux_foundry::value_tag, Completion{WorkExtent::completed}));
    check(old_join.reply.code == CaptureCode::stale && !old_join.release_lifetime);
    auto cleanup_job = perform(std::move(*abort.operation));
    auto terminal = pool.settle(plan.number, abort.ticket,
                                FileResult(flux_foundry::value_tag, std::move(cleanup_job)));
    check(terminal.reply.code == CaptureCode::ok && terminal.release_lifetime && pool.empty());
    GateLane lane(32, 32);
    check(lane.status() == GateCode::ok);
    auto ledger = lane.snapshot_create(root);
    check(ledger.code == Code::ok);
#ifdef PAL_TEST_CONTROLLER_ALLOCATION
    refuse_allocation.store(true);
    auto denied = lane.snapshot_capture_begin(ledger.value, {{"refused", "allocation"}, "full"});
    check(!refuse_allocation.load() && denied.code == CaptureCode::flow_failure &&
          denied.flow_failure == FlowFailure::Kind::allocation);
    check(!denied.active && denied.extent == WorkExtent::not_submitted);
#endif
    auto begun = lane.snapshot_capture_begin(ledger.value, {{"lifetime", "call"}, "full"});
    check(begun.code == CaptureCode::ok && begun.active && begun.number.value);
    check(lane.close() == GateCode::busy);
    check(lane.snapshot_sweep(ledger.value).authority == Code::busy);
    check(lane.snapshot_retire(ledger.value).code == Code::busy);
    check(
        std::get<std::vector<Ref>>(lane.snapshot_apply(ledger.value, References{}).value).empty());
    auto appended = lane.snapshot_capture_apply(begun.number, AppendBytes{"abc"});
    check(appended.code == CaptureCode::ok && appended.active);
    appended = lane.snapshot_capture_apply(begun.number, AppendBytes{std::string("\0\xff", 2)});
    check(appended.code == CaptureCode::ok && appended.active);
    auto completed = lane.snapshot_capture_apply(begun.number, Finalize{});
    check(completed.code == CaptureCode::ok && !completed.active && completed.physical_published &&
          completed.reference);
    auto ref = *completed.reference;
    check(ref.size == 5);
#ifdef PAL_TEST_CONTROLLER_ALLOCATION
    // Failure must settle the preview pin on the owner before the waiter
    // can return; the subsequent read and later reap must see no stale pin.
    refuse_allocation.store(true);
    auto refused_preview = lane.snapshot_preview(ledger.value, {ref, 4});
    check(!refuse_allocation.load() && refused_preview.code == ReapCode::flow_failure &&
          refused_preview.flow_failure == FlowFailure::Kind::allocation &&
          refused_preview.extent == WorkExtent::not_submitted);
#endif
    auto preview = lane.snapshot_preview(ledger.value, {ref, 4});
    check(preview.code == ReapCode::ok && preview.value && preview.value->omitted &&
          !preview.needs_reap);
    check(preview.value->head == "ab" && preview.value->tail == std::string("\0\xef\xbf\xbd", 4));
    auto conflict = ref;
    conflict.digest = "mismatch";
    check(lane.snapshot_preview(ledger.value, {std::move(conflict), 4}).authority ==
          Code::conflict);
    std::ifstream input(ref.path, std::ios::binary);
    std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    check(bytes == std::string("abc\0\xff", 5));
    check(lane.snapshot_capture_apply(begun.number, Finalize{}).code == CaptureCode::stale);
    auto retained =
        std::get<std::vector<Ref>>(lane.snapshot_apply(ledger.value, References{}).value);
    check(retained.size() == 1 && retained.front().id == ref.id);
    auto orphan = root + "/" + std::string(32, 'a') + ".txt";
    auto pending = root + "/" + std::string(32, 'b') + ".pending";
    auto unrelated = root + "/notes.txt";
    std::ofstream(orphan) << "orphan";
    std::ofstream(pending) << "pending";
    std::ofstream(unrelated) << "keep";
#ifdef PAL_TEST_CONTROLLER_ALLOCATION
    refuse_allocation.store(true);
    auto refused_sweep = lane.snapshot_sweep(ledger.value);
    check(!refuse_allocation.load() && refused_sweep.code == ReapCode::flow_failure &&
          refused_sweep.flow_failure == FlowFailure::Kind::allocation &&
          std::filesystem::exists(orphan));
#endif
    auto swept = lane.snapshot_sweep(ledger.value);
    check(swept.code == ReapCode::ok && swept.evidence.removed == 2);
    check(std::filesystem::exists(ref.path) && std::filesystem::exists(unrelated));
    check(!std::filesystem::exists(orphan) && !std::filesystem::exists(pending));

    std::vector<CaptureNumber> captures;
    for (int i = 0; i < 8; ++i) {
        auto result = lane.snapshot_capture_begin(ledger.value, {{"lifetime", "other"}, "full"});
        check(result.code == CaptureCode::ok && result.active);
        captures.push_back(result.number);
    }
    check(lane.snapshot_capture_begin(ledger.value, {{"lifetime", "overflow"}, "full"}).code ==
          CaptureCode::full);
    for (auto id : captures) {
        auto result = lane.snapshot_capture_apply(id, Abandon{});
        check(result.code == CaptureCode::ok && !result.active);
    }
    auto invalid_root = std::string(base) + "/not-directory";
    std::ofstream(invalid_root) << "keep";
    auto invalid_ledger = lane.snapshot_create(invalid_root);
    auto invalid =
        lane.snapshot_capture_begin(invalid_ledger.value, {{"lifetime", "invalid"}, "full"});
    check(invalid.code == CaptureCode::file_failure && !invalid.active &&
          invalid.failure.stage == FileStage::directory);
    check(lane.snapshot_retire(invalid_ledger.value).code == Code::ok);
    check(lane.snapshot_apply(ledger.value, FinishDelivery{{"lifetime", "call"}}).code == Code::ok);
#ifdef PAL_TEST_CONTROLLER_ALLOCATION
    refuse_allocation.store(true);
    auto refused_reap = lane.snapshot_reap(ledger.value);
    check(!refuse_allocation.load() && refused_reap.code == ReapCode::flow_failure &&
          refused_reap.flow_failure == FlowFailure::Kind::allocation &&
          refused_reap.removals.size() == 1 && !refused_reap.removals.front().attempted &&
          std::filesystem::exists(ref.path));
#endif
    auto reaped = lane.snapshot_reap(ledger.value);
    check(reaped.code == ReapCode::ok && reaped.removals.size() == 1 &&
          reaped.removals.front().attempted && reaped.removals.front().failure.ok());
    check(!std::filesystem::exists(ref.path));
    check(lane.snapshot_retire(ledger.value).code == Code::ok);
    check(lane.close() == GateCode::ok);
    std::error_code cleanup;
    std::filesystem::remove_all(base, cleanup);
    check(!cleanup);
    std::cout << "FF capture owner, exact publication and lifetime credit verified\n";
}
