#include "review_store_lane.hpp"
#include <cassert>
#include <cstdio>
#include "fixture_worker.hpp"
#include <unistd.h>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Native review storage requires exception-disabled compilation
#endif

using namespace pal::native_v1::memory::review;

int main() {
    Store in_memory;
    assert(in_memory.configure({"", true, false}).ok());
    auto operation = in_memory.apply(Enter{"operation-one"});
    assert(operation.status.ok() && operation.ticket);
    assert(in_memory.apply(InspectOperation{"operation-one"}).ticket == operation.ticket);
    assert(in_memory.apply(InspectOperation{"other"}).ticket == 0);
    assert(in_memory.apply(Enter{"other"}).status.code == Code::busy);
    assert(in_memory.apply(Close{}).status.code == Code::busy);
    auto first = in_memory.apply(Begin{operation.ticket, 1});
    assert(first.status.ok() && first.ticket);
    assert(in_memory.apply(Begin{operation.ticket, 2}).status.code == Code::busy);
    assert(in_memory.apply(Inspect{operation.ticket, 1}).ticket == first.ticket);
    assert(in_memory.apply(Inspect{operation.ticket, 2}).ticket == 0);
    assert(in_memory.apply(Leave{operation.ticket}).status.code == Code::busy);
    assert(in_memory.apply(Read{first.ticket + 1, "missing"}).status.code == Code::stale);
    assert(in_memory.apply(Insert{first.ticket, {"first", "hash", R"({"x":"中文"})", "1"}})
               .status.ok());
    auto row = in_memory.apply(Read{first.ticket, "first"});
    assert(row.status.ok() && row.rows.size() == 1 && row.rows.front().state == R"({"x":"中文"})");
    assert(in_memory.apply(Finish{first.ticket + 1, true}).status.code == Code::stale);
    assert(in_memory.apply(Finish{first.ticket, false}).status.extent == Extent::rolled_back);
    assert(in_memory.apply(Enter{"other"}).status.code == Code::busy);
    assert(in_memory.apply(Begin{operation.ticket, 1}).status.code == Code::stale);
    auto second = in_memory.apply(Begin{operation.ticket, 2});
    assert(second.ticket > first.ticket);
    assert(in_memory.apply(Read{second.ticket, "first"}).status.code == Code::missing);
    assert(in_memory.apply(Insert{second.ticket, {"first", "hash", "{}", "1"}}).status.ok());
    assert(in_memory.apply(Insert{second.ticket, {"next", "hash2", "{}", "2"}}).status.ok());
    assert(in_memory.apply(Save{second.ticket, "first", R"({"edited":true})", "3"}).status.ok());
    auto list = in_memory.apply(List{second.ticket});
    assert(list.status.ok() && list.rows.size() == 2 && list.rows.front().batch == "first");
    assert(in_memory.apply(Finish{second.ticket, true}).status.extent == Extent::committed);
    assert(in_memory.apply(Leave{operation.ticket + 1}).status.code == Code::stale);
    assert(in_memory.apply(Leave{operation.ticket}).status.ok());
    assert(in_memory.apply(InspectOperation{"operation-one"}).ticket == 0);
    fixture::Worker other([target = &in_memory]() noexcept {
        assert(target->apply(Enter{"foreign"}).status.code == Code::foreign_owner);
    });
    other.join();
    assert(in_memory.apply(Close{}).status.ok());
    assert(in_memory.apply(Enter{"closed"}).status.code == Code::unavailable);

    char path[] = "/tmp/pal-native-review-XXXXXX";
    int descriptor = mkstemp(path);
    assert(descriptor >= 0);
    assert(close(descriptor) == 0);
    {
        Lane lane({path, false, false});
        assert(lane.status().ok());
        auto op = lane.apply(Enter{"lane-operation"});
        auto next = lane.apply(Begin{op.ticket, 1});
        assert(next.status.ok());
        fixture::Worker caller([target = &lane]() noexcept {
            assert(target->apply(Enter{"foreign-operation"}).status.code == Code::busy);
        });
        caller.join();
        assert(lane.apply(Insert{next.ticket, {"durable", "hash", "{}", "1"}}).status.ok());
        assert(lane.apply(Finish{next.ticket, true}).status.extent == Extent::committed);
        auto abandoned = lane.apply(Begin{op.ticket, 2});
        assert(lane.apply(Insert{abandoned.ticket, {"abandoned", "hash", "{}", "2"}}).status.ok());
        // Owner destruction must close the abandoned SQLite transaction.
    }
    {
        sqlite3* raw = nullptr;
        assert(sqlite3_open(path, &raw) == SQLITE_OK);
        pal::native_v1::sqlite::Database db(raw);
        auto schema = R"(PRAGMA foreign_keys=ON;
      CREATE TABLE parent(id INTEGER PRIMARY KEY);
      CREATE TABLE child(id INTEGER REFERENCES parent(id) DEFERRABLE INITIALLY DEFERRED);
      CREATE TRIGGER fail_review AFTER INSERT ON memory_reviews WHEN new.batch_id='deferred'
      BEGIN INSERT INTO child VALUES(1); END;)";
        assert(sqlite3_exec(db.get(), schema, nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    {
        Store durable;
        assert(durable.configure({path, false, false}).ok());
        auto op = durable.apply(Enter{"durable-operation"});
        auto txn = durable.apply(Begin{op.ticket, 1});
        assert(durable.apply(Read{txn.ticket, "durable"}).status.ok());
        assert(durable.apply(Read{txn.ticket, "abandoned"}).status.code == Code::missing);
        assert(durable.apply(Insert{txn.ticket, {"deferred", "hash", "{}", "2"}}).status.ok());
        auto failure = durable.apply(Finish{txn.ticket, true});
        assert(failure.status.code == Code::storage &&
               (failure.status.sqlite_code & 0xff) == SQLITE_CONSTRAINT);
        assert(failure.status.extent == Extent::rolled_back && failure.status.cleanup_code == 0);
        auto retry = durable.apply(Begin{op.ticket, 2});
        assert(retry.status.ok() && retry.ticket > txn.ticket);
        assert(durable.apply(Read{retry.ticket, "deferred"}).status.code == Code::missing);
        assert(durable.apply(Read{retry.ticket, "durable"}).status.ok());
        assert(durable.apply(Finish{retry.ticket, false}).status.extent == Extent::rolled_back);
        assert(durable.apply(Leave{op.ticket}).status.ok());
        assert(durable.apply(Close{}).status.ok());
    }
    {
        Store readonly;
        assert(readonly.configure({path, false, true}).code == Code::read_only);
        assert(readonly.apply(Enter{"readonly"}).status.code == Code::unavailable);
    }
    assert(unlink(path) == 0);
    std::puts("native review record storage and FF transaction receipts passed");
}
