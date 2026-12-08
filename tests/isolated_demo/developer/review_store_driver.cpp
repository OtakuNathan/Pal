#include "review_store_lane.hpp"
#include <cassert>
#include <cstdio>
#include <thread>
#include <unistd.h>

#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Native review storage requires exception-disabled compilation
#endif

using namespace pal::native_v1::memory::review;

int main() {
  Store in_memory;
  assert(in_memory.configure({"", true, false}).ok());
  auto first = in_memory.apply(Begin{});
  assert(first.status.ok() && first.ticket);
  assert(in_memory.apply(Begin{}).status.code == Code::busy);
  assert(in_memory.apply(Read{first.ticket + 1, "missing"}).status.code == Code::stale);
  assert(in_memory.apply(Insert{first.ticket, {"first", "hash", R"({"x":"中文"})", "1"}}).status.ok());
  auto row = in_memory.apply(Read{first.ticket, "first"});
  assert(row.status.ok() && row.rows.size() == 1 && row.rows.front().state == R"({"x":"中文"})");
  assert(in_memory.apply(Finish{first.ticket + 1, true}).status.code == Code::stale);
  assert(in_memory.apply(Finish{first.ticket, false}).status.extent == Extent::rolled_back);
  auto second = in_memory.apply(Begin{});
  assert(second.ticket > first.ticket);
  assert(in_memory.apply(Read{second.ticket, "first"}).status.code == Code::missing);
  assert(in_memory.apply(Insert{second.ticket, {"first", "hash", "{}", "1"}}).status.ok());
  assert(in_memory.apply(Insert{second.ticket, {"next", "hash2", "{}", "2"}}).status.ok());
  assert(in_memory.apply(Save{second.ticket, "first", R"({"edited":true})", "3"}).status.ok());
  auto list = in_memory.apply(List{second.ticket});
  assert(list.status.ok() && list.rows.size() == 2 && list.rows.front().batch == "first");
  assert(in_memory.apply(Finish{second.ticket, true}).status.extent == Extent::committed);
  bool foreign = false;
  std::thread other([&] { foreign = in_memory.apply(Begin{}).status.code == Code::foreign_owner; });
  other.join();
  assert(foreign);

  char path[] = "/tmp/pal-native-review-XXXXXX";
  int descriptor = mkstemp(path);
  assert(descriptor >= 0);
  assert(close(descriptor) == 0);
  {
    Lane lane({path, false, false});
    assert(lane.status().ok());
    auto next = lane.apply(Begin{});
    assert(next.status.ok());
    std::thread caller([&] { foreign = lane.apply(Begin{}).status.code == Code::busy; });
    caller.join();
    assert(foreign);
    assert(lane.apply(Insert{next.ticket, {"durable", "hash", "{}", "1"}}).status.ok());
    assert(lane.apply(Finish{next.ticket, true}).status.extent == Extent::committed);
    auto abandoned = lane.apply(Begin{});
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
    auto txn = durable.apply(Begin{});
    assert(durable.apply(Read{txn.ticket, "durable"}).status.ok());
    assert(durable.apply(Read{txn.ticket, "abandoned"}).status.code == Code::missing);
    assert(durable.apply(Insert{txn.ticket, {"deferred", "hash", "{}", "2"}}).status.ok());
    auto failure = durable.apply(Finish{txn.ticket, true});
    assert(failure.status.code == Code::storage && (failure.status.sqlite_code & 0xff) == SQLITE_CONSTRAINT);
    assert(failure.status.extent == Extent::rolled_back && failure.status.cleanup_code == 0);
    auto retry = durable.apply(Begin{});
    assert(retry.status.ok() && retry.ticket > txn.ticket);
    assert(durable.apply(Read{retry.ticket, "deferred"}).status.code == Code::missing);
    assert(durable.apply(Read{retry.ticket, "durable"}).status.ok());
    assert(durable.apply(Finish{retry.ticket, false}).status.extent == Extent::rolled_back);
  }
  {
    Store readonly;
    assert(readonly.configure({path, false, true}).code == Code::read_only);
    assert(readonly.apply(Begin{}).status.code == Code::unavailable);
  }
  assert(unlink(path) == 0);
  std::puts("native review record storage and FF transaction receipts passed");
}
