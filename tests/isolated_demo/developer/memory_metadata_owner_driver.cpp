#include "pal_native/memory_checkpoint_metadata.hpp"
#include <cstdlib>
#include <thread>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Memory metadata owner must compile without exceptions
#endif

using namespace pal::native_v1::persistence::memory_metadata;
namespace {
void check(bool value) {
    if (!value)
        std::abort();
}
CompactionRecord record(std::string id, std::string cleanup = "ok") {
    return {std::move(id), "installed", 1,  2,  "summary",          "stamp",
            "successor",   3,           {}, {}, std::move(cleanup), "time"};
}
}
int main() {
    Owner owner;
    check(owner.replace({7, {"old", "keep"}, {record("first")}}).code == Code::ok);
    check(owner.apply({MutationKind::epoch, {9}, {}}).code == Code::ok);
    check(owner
              .apply({MutationKind::merge_receipts,
                      {0, {}, {record("first", "pending"), record("second")}},
                      {}})
              .code == Code::ok);
    check(owner
              .apply({MutationKind::merge_receipts,
                      {0, {}, {record("valid"), record("bad", "invalid")}},
                      {}})
              .code == Code::invalid_field);
    check(owner.apply({MutationKind::union_background, {0, {"new", ""}}, {}}).code ==
          Code::invalid_background);
    check(owner.apply({MutationKind::union_background, {0, {"new", "new", "keep"}}, {}}).code ==
          Code::ok);
    check(owner.apply({MutationKind::subtract_background, {0, {"old", ""}}, {}}).code == Code::ok);
    check(owner.apply({MutationKind::erase_receipt, {}, "second"}).code == Code::ok);
    check(owner.apply({MutationKind::erase_receipt, {}, "missing"}).code == Code::missing_receipt);
    check(owner.apply({MutationKind::replace_receipts, {3, {}, {}}, {}}).code ==
          Code::invalid_field);
    auto value = owner.read();
    check(value.context_epoch == 9 && value.receipts.size() == 1 &&
          value.receipts[0].op_id == "first" && value.receipts[0].cleanup_status == "pending");
    check(value.background_ids == std::vector<std::string>({"keep", "new"}));
    std::thread foreign(
        [&] { check(owner.apply({MutationKind::epoch, {15}, {}}).code == Code::wrong_owner); });
    foreign.join();
    check(owner.read().context_epoch == 9);
    check(owner.apply({MutationKind::replace_receipts, {}, {}}).code == Code::ok);
    check(owner.apply({MutationKind::replace_background, {}, {}}).code == Code::ok);
    value = owner.read();
    check(value.context_epoch == 9 && value.receipts.empty() && value.background_ids.empty());
    auto packed = encode({12, {"z", "a", "z"}, {record("restore", "pending")}});
    check(packed.code == EncodeCode::ok);
    check(owner.restore({packed.bytes, Projection::retired}).code == Code::ok);
    value = owner.read();
    check(value.context_epoch == 12 && value.receipts.size() == 1 &&
          value.receipts[0].op_id == "restore");
    check(value.background_ids == std::vector<std::string>({"a", "z"}));
    check(owner.restore({{0xc1}, Projection::retired}).code == Code::invalid_wire);
    auto invalid = encode({13, {"new"}, {record("bad", "invalid")}});
    check(owner.restore({std::move(invalid.bytes)}).code == Code::invalid_field);
    std::thread foreign_restore(
        [&] { check(owner.restore({packed.bytes}).code == Code::wrong_owner); });
    foreign_restore.join();
    check(owner.read().context_epoch == 12 && owner.read().receipts[0].op_id == "restore");
    check(Owner(2).restore({std::move(packed.bytes)}).code == Code::invalid_field);
    auto captured = owner.capture({HistoryRootRecord{"incarnation", "cut", 1, 2, 3, 4, {}}});
    check(captured.code == Code::ok && captured.value && captured.value->context_epoch == 12);
    check(captured.value->history_root &&
          captured.value->history_root->incarnation == "incarnation");
    check(owner.apply({MutationKind::epoch, {19}, {}}).code == Code::ok);
    check(captured.value->context_epoch == 12 && captured.value->receipts[0].op_id == "restore");
    std::thread foreign_capture([&] { check(owner.capture({}).code == Code::wrong_owner); });
    foreign_capture.join();
    check(Owner(2).capture({}).code == Code::invalid_field);
    auto full_header = encode(std::move(*captured.value));
    check(full_header.code == EncodeCode::ok);
    check(owner.restore({std::move(full_header.bytes), Projection::detached_retired}).code ==
          Code::unknown_field);
    check(owner.read().context_epoch == 19);
    check(owner.restore({{0x80}, Projection::detached_retired}).code == Code::ok);
    check(owner.read().context_epoch == 0 && owner.read().receipts.empty());
}
