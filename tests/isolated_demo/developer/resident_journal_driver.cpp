#include "lane.hpp"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <source_location>
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
#error "resident journal must compile with exceptions disabled"
#endif
using namespace pal::native_v1::persistence;
void check(bool ok, std::source_location location = std::source_location::current()) {
    if (!ok) {
        std::cerr << "resident journal invariant failed at " << location.line() << "\n";
        std::abort();
    }
}
Json snapshot(std::string text, std::string stage = "round") {
    Json message = {{"message_id", "m"}, {"text", std::move(text)}};
    Json turn = {{"turn_id", "t"}, {"messages", Json::array({std::move(message)})}};
    return {
        {"schema_version", "1"},
        {"logical_coroutine_id", "pal:resident"},
        {"workflow_id", "pal:resident"},
        {"stage_key", std::move(stage)},
        {"sequence", 1},
        {"producer_fencing_token", 1},
        {"runtime_spec_hash", "spec"},
        {"modules", {{"memory", {{"payload", {{"l1_turns", Json::array({std::move(turn)})}}}}}}}};
}
PackedValue packed(Json value) {
    auto result = encode_value(value);
    check(result.failure.ok());
    return {std::move(result.value)};
}
struct FailOnceSync {
    inline static bool fail = false;
    static int sync(int dir) noexcept {
        if (std::exchange(fail, false)) {
            errno = EIO;
            return -1;
        }
        return ::fsync(dir);
    }
};
SnapshotShellQuery typed_shell(Json value) {
    SnapshotShellQuery query{
        {value["logical_coroutine_id"].get<std::string>(), value["workflow_id"].get<std::string>(),
         value["stage_key"].get<std::string>(), value["sequence"].get<std::uint64_t>(),
         value["producer_fencing_token"].get<std::uint64_t>(),
         value["runtime_spec_hash"].get<std::string>()},
        {}};
    for (auto it = value["modules"].begin(); it != value["modules"].end(); ++it)
        query.modules.push_back({it.key(), it.value()["schema_version"].get<std::string>(),
                                 packed(it.value()["payload"])});
    return query;
}
void typed_shell_contract() {
    auto value = snapshot("persistent metadata");
    value["modules"]["memory"]["schema_version"] = "6";
    value["modules"]["custom"] = {
        {"schema_version", "opaque"},
        {"payload", {{"large", 9223372036854775808ULL}, {"text", "中"}, {"null", nullptr}}}};
    auto query = typed_shell(value);
    auto decoded = decode_history_shell(query);
    check(decoded.failure.ok() && semantic_equal(&decoded.value, &value));
    auto duplicate = query;
    duplicate.modules.push_back(duplicate.modules.front());
    check(decode_history_shell(std::move(duplicate)).failure.code == Code::invalid);
    auto invalid = query;
    invalid.modules.front().payload = packed(Json::array());
    check(decode_history_shell(std::move(invalid)).failure.code == Code::invalid);
    invalid = query;
    invalid.identity.producer_fencing_token = 0;
    check(decode_history_shell(std::move(invalid)).failure.code == Code::invalid);
    invalid = query;
    invalid.modules.front().schema_version = "";
    check(decode_history_shell(std::move(invalid)).failure.code == Code::invalid);
    invalid = query;
    invalid.modules.front().payload = {Bytes{0x81, 0xa1, 'x', 0xc4, 1, 0}};
    check(decode_history_shell(std::move(invalid)).failure.code == Code::invalid);
    // Nested module value may be valid independently yet exceed the global
    // snapshot depth limit after insertion under modules/record/payload.
    invalid = query;
    Json nested = nullptr;
    for (unsigned i = 0; i < 126; ++i)
        nested = Json::array({std::move(nested)});
    invalid.modules.front().payload = packed(Json{{"nested", std::move(nested)}});
    check(decode_history_shell(std::move(invalid)).failure.code == Code::invalid);
}
void recovery_view_contract() {
    auto value = snapshot("preserved message");
    auto& turn = value["modules"]["memory"]["payload"]["l1_turns"][0];
    turn["state"] = "active";
    turn["metadata"] = {{"nested", {{"text", "opaque"}}}};
    auto indexed = index_snapshot(value);
    check(indexed.failure.ok());
    auto before = indexed.value;
    auto recovery = restore_snapshot(indexed.value, 1, SnapshotReadView::resident_recovery);
    auto normal = restore_snapshot(indexed.value, 1);
    check(recovery.failure.ok() && normal.failure.ok() && indexed.value == before &&
          semantic_equal(&normal.value, &value) &&
          normal.value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"] ==
              value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"]);
    turn["state"] = "interrupted";
    turn["metadata"]["interrupt_reason"] = "resident process restart";
    check(semantic_equal(&recovery.value, &value));
}
void shell_ancestor_and_root_order_contract() {
    std::array<char, 48> scratch{};
    std::snprintf(scratch.data(), scratch.size(), "/tmp/pal-shell-order-XXXXXX");
    auto root = ::mkdtemp(scratch.data());
    check(root != nullptr);
    Hash key{};
    key.fill(0x47);
    auto replay_block =
        Json{{"type", "tool_use"},
             {"id", "call_1"},
             {"name", "edit_file"},
             {"input", Json{{"path", "a.py"}, {"target", "foo"}, {"replacement", "bar"}}}};
    auto expected_dump = replay_block.dump();
    Json turn1 = {{"turn_id", "t1"},
                  {"messages", Json::array({Json{{"message_id", "m1"}, {"text", "unchanged"}}})}};
    Json turn2 = {
        {"turn_id", "t2"},
        {"messages",
         Json::array({Json{{"message_id", "m2"},
                           {"replay", Json{{"content", Json::array({replay_block})}}}}})}};
    Json shell = {
        {"schema_version", "1"},
        {"logical_coroutine_id", "pal:resident"},
        {"workflow_id", "pal:resident"},
        {"stage_key", "round"},
        {"sequence", 1},
        {"producer_fencing_token", 1},
        {"runtime_spec_hash", "spec"},
        {"modules",
         {{"memory", {{"schema_version", "6"}, {"payload", {{"l1_turns", Json::array()}}}}}}}};
    auto keys1 = Json::array({Json::array({"t1", 1}), Json::array({"t2", 1})});
    auto keys2 = Json::array({Json::array({"t1", 1}), Json::array({"t2", 2})});
    JournalOwner<FailOnceSync> owner(root, Key(key), false);
    check(owner.read().failure.ok());
    auto base = owner.save_history(typed_shell(shell),
                                   packed(Json{{"table", 1},
                                               {"prior_table", 0},
                                               {"prior", Json::array()},
                                               {"keys", keys1},
                                               {"changed", Json::array({turn1, turn2})}}),
                                   false);
    check(base.failure.ok() && base.sequence == 1);
    // P1: Adding a new field to memory.payload before turn_order/turn_records on a partial
    // save must never overwrite turn_records with an empty shell; both same-process read and
    // cold read must succeed and retain unchanged turn1 alongside updated turn2.
    Json shell2 = shell;
    shell2["modules"]["memory"]["payload"] = {{"shell_meta", "added"}, {"l1_turns", Json::array()}};
    Json turn2_updated = turn2;
    turn2_updated["messages"][0]["text"] = "updated";
    auto partial = owner.save_history(typed_shell(shell2),
                                      packed(Json{{"table", 1},
                                                  {"prior_table", 1},
                                                  {"prior", keys1},
                                                  {"keys", keys2},
                                                  {"changed", Json::array({turn2_updated})}}),
                                      false);
    check(partial.failure.ok() && partial.sequence == 2);
    auto verify_both = [&](JournalOwner<FailOnceSync>& reader) {
        auto reply = reader.read();
        check(reply.failure.ok() && reply.sequence == 2);
        auto decoded = decode_value(std::move(reply.snapshot));
        check(decoded.failure.ok());
        auto const& payload = decoded.value["modules"]["memory"]["payload"];
        check(payload["shell_meta"] == "added");
        auto const& turns = payload["l1_turns"];
        check(turns.size() == 2 && turns[0]["turn_id"] == "t1" &&
              turns[0]["messages"][0]["text"] == "unchanged");
        check(turns[1]["turn_id"] == "t2" && turns[1]["messages"][0]["text"] == "updated" &&
              turns[1]["messages"][0]["replay"]["content"][0].dump() == expected_dump);
    };
    verify_both(owner);
    {
        JournalOwner<FailOnceSync> cold(root, Key(key), true);
        verify_both(cold);
    }
    // P2: Permuting root envelope keys with a value update must keep memory and disk identical
    // across subsequent authenticated verification and cold replay.
    Json permuted = {
        {"modules",
         {{"memory",
           {{"schema_version", "6"},
            {"payload",
             {{"shell_meta", "added"}, {"l1_turns", Json::array({turn1, turn2_updated})}}}}}}},
        {"runtime_spec_hash", "spec"},
        {"stage_key", "permuted-root"},
        {"producer_fencing_token", 1},
        {"sequence", 3},
        {"workflow_id", "pal:resident"},
        {"logical_coroutine_id", "pal:resident"},
        {"schema_version", "1"}};
    auto saved_perm = owner.save(packed(permuted), false);
    check(saved_perm.failure.ok() && saved_perm.sequence == 3);
    permuted["stage_key"] = "verified-after-permuted";
    auto rebased = owner.save(packed(permuted), true);
    check(rebased.failure.ok() && rebased.sequence == 4);
    {
        JournalOwner<FailOnceSync> cold(root, Key(key), true);
        auto reply = cold.read();
        check(reply.failure.ok() && reply.sequence == 4);
        auto decoded = decode_value(std::move(reply.snapshot));
        check(decoded.failure.ok() && decoded.value["stage_key"] == "verified-after-permuted" &&
              decoded.value["modules"]["memory"]["payload"]["l1_turns"][1]["messages"][0]["replay"]
                           ["content"][0]
                               .dump() == expected_dump);
    }
    std::error_code error;
    std::filesystem::remove_all(root, error);
    check(!error);
}
void shell_delta_contract() {
    auto indexed = index_snapshot(snapshot(std::string(80000, 'x')));
    check(indexed.failure.ok());
    auto& old = indexed.value;
    old["modules"]["execution"] = {{"payload", {{"turn_records", "independent"}, {"clock", 1}}}};
    auto expected = old;
    expected["modules"]["execution"]["payload"]["turn_records"] = "changed";
    expected["modules"]["execution"]["payload"]["clock"] = 2;
    auto shell = expected;
    (*memory_payload(&shell))["turn_records"] = Json::object();
    auto operations = delta(&old, &shell, DeltaScope::history_shell);
    check(operations.size() == 2 && operations == delta(&old, &expected));
    check(!shell_touches_records_ancestor(&operations));
    check(pal::native_v1::persistence::apply(&old, std::move(operations)) && old == expected);
    check(delta(&old, &shell).size() == 1);
}
int main() {
    shell_delta_contract();
    typed_shell_contract();
    recovery_view_contract();
    shell_ancestor_and_root_order_contract();
    std::array<char, 48> scratch{};
    std::snprintf(scratch.data(), scratch.size(), "/tmp/pal-mapped-journal-XXXXXX");
    auto root = ::mkdtemp(scratch.data());
    check(root != nullptr);
    Hash key{};
    key.fill(0x23);
    JournalOwner<FailOnceSync> a(root, Key(key), false);
    check(a.read().failure.ok());
    auto value = snapshot(std::string(20000, 'q') + "secret-plaintext-marker");
    value["modules"]["memory"]["payload"]["l1_turns"][0]["state"] = "active";
    value["modules"]["memory"]["schema_version"] = "6";
    auto base = a.save(packed(value), false);
    check(base.failure.ok() && base.failure.extent == Extent::committed && base.sequence == 1 &&
          base.changed);
    Journal b(root, Key(key), false);
    auto recovery = b.read(SnapshotReadView::resident_recovery);
    auto recovery_value = decode_value(std::move(recovery.snapshot));
    check(recovery.failure.ok() && recovery.sequence == 1 && recovery_value.failure.ok() &&
          recovery_value.value["modules"]["memory"]["payload"]["l1_turns"][0]["state"] ==
              "interrupted");
    auto b_read = decode_value(b.read().snapshot);
    check(b_read.failure.ok() && semantic_equal(&b_read.value, &value) &&
          b_read.value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"] ==
              value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"]);
    auto changed = value;
    changed["stage_key"] = "changed";
    auto delta = a.save(packed(changed), false);
    check(delta.failure.ok() && delta.sequence == 2 && delta.last_bytes < base.last_bytes / 5);
    check(b.save(packed(changed), false).failure.code == Code::stale);
    check(b.read().sequence == 2);
    check(a.save(packed(changed), false).changed == false);
    {
        auto reader = directory(root, false);
        check(reader.failure.ok());
        check(a.save(packed(value), false).failure.code == Code::busy);
        Key active(key);
        auto head = read_head(reader.value.get(), &active);
        check(head.failure.ok() && head.value);
        auto name = log_name(head.value->generation);
        std::ifstream encrypted(std::string(root) + "/data/core/" + name, std::ios::binary);
        std::string ciphertext{std::istreambuf_iterator<char>(encrypted),
                               std::istreambuf_iterator<char>()};
        check(ciphertext.find("secret-plaintext-marker") == std::string::npos);
    }
    // A real rename occurred but directory synchronization failed.
    FailOnceSync::fail = true;
    auto uncertain = a.save(packed(value), false);
    check(uncertain.failure.code == Code::uncertain &&
          uncertain.failure.extent == Extent::unknown && uncertain.sequence == 2);
    // Reload the actual authenticated cursor, rebase, and never reuse seq 3.
    auto recovered = a.save(packed(changed), false);
    check(recovered.failure.ok() && recovered.sequence == 4);
    std::string old_name;
    {
        auto dir = directory(root, true);
        check(dir.failure.ok());
        Key active(key);
        auto head = read_head(dir.value.get(), &active);
        check(head.failure.ok() && head.value);
        old_name = log_name(head.value->generation);
        Descriptor out(::openat(dir.value.get(), old_name.c_str(), O_WRONLY | O_APPEND));
        check(out.valid());
        check(::write(out.get(), "uncommitted", 11) == 11);
    }
    check(a.read().sequence == 4);
    check(a.save(packed(value), false).sequence == 5);
    {
        auto dir = directory(root, true);
        check(dir.failure.ok());
        Key active(key);
        auto head = read_head(dir.value.get(), &active);
        check(head.failure.ok() && head.value);
        Descriptor out(::openat(dir.value.get(), old_name.c_str(), O_RDWR));
        unsigned char byte = 0;
        check(::pread(out.get(), &byte, 1, record_header_size) == 1);
        byte ^= 1;
        check(::pwrite(out.get(), &byte, 1, record_header_size) == 1);
    }
    check(a.read().failure.code == Code::authentication);
    check(a.save(packed(changed), true).failure.code == Code::authentication);
    check(a.reset(packed(changed)).sequence == 6);
    check(std::filesystem::exists(std::string(root) + "/data/core/" + old_name));
    {
        Lane lane(root, Key(key), false);
        check(lane.status().ok() && lane.read().sequence == 6);
        auto result = lane.save(packed(value), false);
        check(result.failure.ok() && result.sequence == 7);
        auto decoded = decode_value(lane.read().snapshot);
        check(decoded.failure.ok() && decoded.value["sequence"] == 7);
    }
    {
        JournalOwner<FailOnceSync> owner(root, Key(key), false);
        check(owner.read().sequence == 7);
        auto shell = value;
        auto& turns = shell["modules"]["memory"]["payload"]["l1_turns"];
        auto turn = turns.front();
        turns = Json::array();
        auto key1 = Json::array({Json::array({"t", 1})}),
             key2 = Json::array({Json::array({"t", 2})});
        auto full = [&](Json keys, Json record) {
            return packed(Json{{"table", 7},
                               {"prior_table", 0},
                               {"prior", Json::array()},
                               {"keys", std::move(keys)},
                               {"changed", Json::array({std::move(record)})}});
        };
        check(!owner.save_history(packed(shell), full(key1, turn), false).changed);
        turn["messages"][0]["text"] = "updated";
        shell["stage_key"] = "history-delta";
        auto partial = packed(Json{{"table", 7},
                                   {"prior_table", 7},
                                   {"prior", key1},
                                   {"keys", key2},
                                   {"changed", Json::array({turn})}});
        FailOnceSync::fail = true;
        auto unknown = owner.save_history(packed(shell), partial, false);
        check(unknown.failure.extent == Extent::unknown && unknown.sequence == 7);
        check(owner.save_history(packed(shell), std::move(partial), false).failure.code ==
              Code::stale);
        auto resumed = owner.save_history(typed_shell(shell), full(key2, turn), false);
        check(resumed.failure.ok() && resumed.sequence == 9);
        auto restored = decode_value(owner.read().snapshot);
        check(
            restored.failure.ok() &&
            semantic_equal(&restored.value["modules"]["memory"]["payload"]["l1_turns"][0], &turn) &&
            restored.value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"] ==
                turn["messages"]);
        // Non-alphabetical wire JSON key order (e.g. replay blocks and tool_use inputs)
        // must survive base writes, partial deltas, key-reordering deltas, and cold reads byte-for-byte.
        auto replay_block =
            Json{{"type", "tool_use"},
                 {"id", "call_1"},
                 {"name", "edit_file"},
                 {"input", Json{{"path", "a.py"}, {"target", "foo"}, {"replacement", "bar"}}}};
        auto expected_dump = replay_block.dump();
        check(
            expected_dump ==
            "{\"type\":\"tool_use\",\"id\":\"call_1\",\"name\":\"edit_file\",\"input\":{\"path\":\"a.py\",\"target\":\"foo\",\"replacement\":\"bar\"}}");
        turn["messages"][0]["replay"] = Json{{"content", Json::array({replay_block})}};
        auto key3 = Json::array({Json::array({"t", 3})});
        auto saved_order = owner.save_history(typed_shell(shell), full(key3, turn), false);
        check(saved_order.failure.ok() && saved_order.sequence == 10);
        {
            JournalOwner<FailOnceSync> cold(root, Key(key), true);
            auto cold_read = decode_value(cold.read().snapshot);
            check(cold_read.failure.ok() &&
                  cold_read
                          .value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"][0]
                                ["replay"]["content"][0]
                          .dump() == expected_dump);
        }
        auto reordered_block =
            Json{{"type", "tool_use"},
                 {"id", "call_1"},
                 {"name", "edit_file"},
                 {"input", Json{{"replacement", "bar"}, {"path", "a.py"}, {"target", "foo"}}}};
        auto reordered_dump = reordered_block.dump();
        turn["messages"][0]["replay"] = Json{{"content", Json::array({reordered_block})}};
        auto key4 = Json::array({Json::array({"t", 4})});
        auto reorder_partial = packed(Json{{"table", 7},
                                           {"prior_table", 7},
                                           {"prior", key3},
                                           {"keys", key4},
                                           {"changed", Json::array({turn})}});
        auto saved_reorder =
            owner.save_history(typed_shell(shell), std::move(reorder_partial), false);
        check(saved_reorder.failure.ok() && saved_reorder.sequence == 11);
        {
            JournalOwner<FailOnceSync> cold(root, Key(key), true);
            auto cold_read = decode_value(cold.read().snapshot);
            check(cold_read.failure.ok() &&
                  cold_read
                          .value["modules"]["memory"]["payload"]["l1_turns"][0]["messages"][0]
                                ["replay"]["content"][0]
                          .dump() == reordered_dump);
        }
    }
    {
        Lane lane(root, Key(key), false, true);
        check(lane.status().ok() && lane.wake_fd() >= 0);
        check(lane.read().failure.code == Code::unavailable);
        auto submitted = lane.submit_read();
        check(submitted.failure.ok() && submitted.ticket.value);
        check(lane.submit_save(packed(value), false).failure.code == Code::busy);
        check(lane.submit_archive({{"inc", {}, {}}, true}).failure.code == Code::busy);
        check(lane.close_async().code == Code::busy);
        check(lane.take({submitted.ticket.value + 1}).transport.code == Code::stale);
        std::thread foreign([&] { check(lane.submit_read().failure.code == Code::unavailable); });
        foreign.join();
        auto join = [&](JournalNumber ticket) {
            pollfd descriptor{lane.wake_fd(), POLLIN, 0};
            check(::poll(&descriptor, 1, 5000) == 1);
            auto result = lane.take(ticket);
            check(result.transport.ok() && result.ready && result.reply.failure.ok());
            return std::move(result.reply);
        };
        check(join(submitted.ticket).sequence == 11);
        check(lane.take(submitted.ticket).transport.code == Code::stale);
        auto recovery = lane.submit_read(SnapshotReadView::resident_recovery);
        check(recovery.failure.ok());
        auto view = decode_value(join(recovery.ticket).snapshot);
        check(view.failure.ok() &&
              view.value["modules"]["memory"]["payload"]["l1_turns"][0]["state"] == "interrupted");
        auto write = lane.submit_save(packed(value), false);
        check(write.failure.ok() && write.ticket.value != submitted.ticket.value);
        check(join(write.ticket).sequence == 12);
        // Archive jobs join the same FF producer and independently typed
        // receipt. A pending archive excludes journal admission and close.
        auto archive = lane.submit_archive({{"inc", {}, {}}, true});
        check(archive.failure.ok() && lane.archive_wake_fd() >= 0);
        check(lane.submit_read().failure.code == Code::busy);
        check(lane.close_async().code == Code::busy);
        check(lane.take_archive({archive.ticket.value + 1}).transport.code == Code::stale);
        pollfd archive_descriptor{lane.archive_wake_fd(), POLLIN, 0};
        check(::poll(&archive_descriptor, 1, 5000) == 1);
        auto archived = lane.take_archive(archive.ticket);
        check(archived.transport.ok() && archived.ready &&
              std::holds_alternative<archive_outbox::ReconcileReceipt>(archived.reply));
        check(std::get<archive_outbox::ReconcileReceipt>(archived.reply).stage ==
              archive_outbox::ReconcileStage::complete);
        auto inventory = lane.submit_archive_inventory();
        check(inventory.failure.ok());
        check(::poll(&archive_descriptor, 1, 5000) == 1);
        auto listed = lane.take_archive(inventory.ticket);
        check(listed.transport.ok() && listed.ready &&
              std::holds_alternative<archive_outbox::Inventory>(listed.reply));
        check(std::get<archive_outbox::Inventory>(listed.reply).names.empty());
        check(lane.take_archive(archive.ticket).transport.code == Code::stale);
        auto again = lane.submit_read();
        check(again.failure.ok() && join(again.ticket).sequence == 12);

        check(lane.close_async().ok() && lane.close_async().ok());
        check(lane.submit_read().failure.code == Code::unavailable);
        check(lane.submit_archive({{"inc", {}, {}}, true}).failure.code == Code::unavailable);
    }
    // Malformed/deep/binary MessagePack fails without throwing or aborting.
    check(!decode_value(Bytes{0x81, 0xa1, 'x', 0xc4, 1, 0}).failure.ok());
    Bytes nested(170, 0x91);
    nested.push_back(0xc0);
    check(!decode_value(std::move(nested)).failure.ok());
    check(!decode_value(Bytes{0xa1, 0xff}).failure.ok());
    check(!decode_value(Bytes{0x82, 0xa1, 'x', 1, 0xa1, 'x', 2}).failure.ok());
    std::error_code error;
    std::filesystem::remove_all(root, error);
    check(!error);
    std::cout
        << "native FF mmap journal, authentication, exact cursor and uncertain recovery verified\n";
}
