#include "checkpoint_recovery.hpp"
#include <cstdlib>
using namespace pal::native_v1::history;
namespace ir = pal::native_v1::ir;
namespace transfer = pal::native_v1::transfer;
void check(bool ok) {
    if (!ok)
        std::abort();
}
ir::Json message(std::string id, std::string text) {
    return {{"role", "user"},
            {"message_id", id},
            {"parts", ir::Json::array({{{"kind", "text"}, {"text", text}}})},
            {"state", "complete"},
            {"semantic_kind", ""},
            {"prompt_region", "unspecified"},
            {"replay", nullptr},
            {"metadata", ir::Json::object()}};
}
std::string row(ir::Json value) {
    return ir::Json{{"turn_id", "t"},
                    {"state", "active"},
                    {"revision", 0},
                    {"metadata", ir::Json::object()},
                    {"messages", ir::Json::array({value})}}
        .dump();
}
std::string turn(std::string text) {
    return row(message("m", transfer::move(text)));
}
std::string turn_with_ref() {
    auto value = message("m", "legacy");
    value.at("metadata").emplace("result_snapshots", ir::Json::array({"retained"}));
    return row(transfer::move(value));
}
int main() {
    TurnTable table;
    auto open = table.prepare(TableChange::append, {{turn("original")}});
    check(bool(open.outcome) && bool(table.publish(open.ticket)));
    RoundCapture cache;
    CheckpointCursor base;
    auto ordinary = table.checkpoint(base);
    auto initial = table.checkpoint(base, &cache);
    check(bool(initial.outcome) && cache.pending && !cache.reused &&
          initial.references == ordinary.references);
    auto held = *cache.pending;
    for (unsigned i = 1; i <= 18; ++i) {
        auto next = table.prepare_context("t",
                                          {ContextAppendKind::user,
                                           {{message("u" + std::to_string(i), "更多").dump()}},
                                           {},
                                           "",
                                           "null",
                                           ""},
                                          false);
        check(bool(next.outcome) && bool(table.publish(next.ticket)));
        auto queued = table.checkpoint(initial.cursor, &cache);
        auto legacy = table.checkpoint(initial.cursor);
        check(bool(queued.outcome) && cache.pending && cache.reused == i &&
              cache.pending->runs.front() == held.runs.front());
        check(cache.pending->flatten() == legacy.payload && queued.references == legacy.references);
        lease::access::make_rw(initial).assign(transfer::move(queued));
    }
    // Same turn and message IDs with different bytes must not reuse a leaf.
    auto replaced = table.prepare(TableChange::replace_all, {{turn("changed")}});
    check(bool(replaced.outcome) && bool(table.publish(replaced.ticket)));
    auto updated = table.checkpoint(base, &cache);
    check(bool(updated.outcome) && cache.pending && !cache.reused &&
          cache.pending->flatten() == table.checkpoint(base).payload);
    check(held.flatten() == ordinary.payload);
    auto retained = table.prepare(TableChange::replace_all, {{turn_with_ref()}});
    check(bool(retained.outcome) && bool(table.publish(retained.ticket)));
    auto guarded = table.checkpoint(base, &cache);
    check(bool(guarded.outcome) && !cache.pending &&
          guarded.payload == table.checkpoint(base).payload && guarded.references != "[]");
    return 0;
}
