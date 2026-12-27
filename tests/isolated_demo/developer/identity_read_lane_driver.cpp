#include "read_lane.hpp"
#include <cassert>
#include <poll.h>
#include <unistd.h>

#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Identity read lane must compile without exceptions
#endif
namespace i = pal::native_v1::identity;
namespace p = pal::native_v1::persistence;
using pal::native_v1::sqlite::Database;
static void sql(sqlite3* db, char const* text) {
    assert(sqlite3_exec(db, text, nullptr, nullptr, nullptr) == SQLITE_OK);
}
static i::ServiceReply join(i::ReadLane& lane, p::Admission admission) {
    assert(admission.failure.ok() && admission.ticket.value);
    for (;;) {
        auto reply = lane.take(admission.ticket);
        assert(reply.transport.ok());
        if (reply.ready)
            return std::move(reply.reply);
        pollfd wait{lane.wake_fd(), POLLIN, 0};
        int ready;
        do {
            ready = ::poll(&wait, 1, 5000);
        } while (ready < 0 && errno == EINTR);
        assert(ready == 1 && (wait.revents & (POLLIN | POLLHUP)));
    }
}
int main() {
    char path[] = "/tmp/pal-identity-read-lane-XXXXXX";
    auto fd = mkstemp(path);
    assert(fd >= 0 && ::close(fd) == 0);
    struct Cleanup {
        char const* path;
        ~Cleanup() {
            unlink(path);
        }
    } cleanup{path};
    sqlite3* raw = nullptr;
    assert(sqlite3_open(path, &raw) == SQLITE_OK);
    Database db(raw);
    sql(db.get(),
        "CREATE TABLE pal_personas(persona_id TEXT PRIMARY KEY,display_name TEXT NOT NULL,language TEXT NOT NULL,vibe TEXT,tone TEXT,"
        "core_policy TEXT NOT NULL,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
        "CREATE TABLE user_preferences(preference_id TEXT PRIMARY KEY,style_preference TEXT,timezone TEXT,preferences_blob TEXT NOT NULL,"
        "created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
        "INSERT INTO pal_personas VALUES('default','Original Pal','en',NULL,NULL,'[]','initial','initial');"
        "INSERT INTO user_preferences VALUES('default','brief','UTC','{}','initial','initial');");
    i::ReadLane lane(path);
    assert(lane.status().ok() && lane.storage_status());
    auto calendar = lane.archive_timezone();
    assert(calendar.storage && calendar.timezone == "UTC");
    auto first = lane.submit(i::ReadOperation::prompt);
    assert(first.failure.ok());
    assert(lane.submit(i::ReadOperation::refresh).failure.code == p::Code::busy);
    assert(lane.take({first.ticket.value + 1}).transport.code == p::Code::stale);
    assert(lane.failed_wait({first.ticket.value + 1}, UV_EIO).transport.code == p::Code::stale);
    assert(lane.close().code == p::Code::busy);
    std::thread foreign([&] {
        assert(lane.submit(i::ReadOperation::inspect).failure.code == p::Code::unavailable);
        assert(lane.take(first.ticket).transport.code == p::Code::unavailable);
        assert(lane.close().code == p::Code::unavailable);
        assert(lane.failed_wait(first.ticket, UV_EIO).transport.code == p::Code::unavailable);
    });
    foreign.join();
    auto original = join(lane, first);
    assert(original.storage && original.snapshot.persona &&
           original.snapshot.persona->name == "Original Pal");
    assert(original.prompt.system == "You are Original Pal, a persistent personal AI assistant.");
    assert(lane.take(first.ticket).transport.code == p::Code::stale);
    sql(db.get(), "UPDATE pal_personas SET display_name='Updated Pal'");
    auto cached = join(lane, lane.submit(i::ReadOperation::inspect));
    assert(cached.storage && cached.snapshot.persona &&
           cached.snapshot.persona->name == "Original Pal");
    auto updated = join(lane, lane.submit(i::ReadOperation::prompt));
    assert(updated.storage && updated.snapshot.persona &&
           updated.snapshot.persona->name == "Updated Pal");
    assert(updated.prompt.system == "You are Updated Pal, a persistent personal AI assistant." &&
           original.prompt.system == "You are Original Pal, a persistent personal AI assistant.");
    sql(db.get(),
        "UPDATE pal_personas SET core_policy='invalid'; UPDATE user_preferences SET timezone='Pacific/Kiritimati'");
    assert(lane.archive_timezone().timezone == "UTC");
    {
        i::ReadLane next(path);
        assert(next.status().ok() && next.archive_timezone().storage &&
               next.archive_timezone().timezone == "Pacific/Kiritimati");
        assert(next.close().ok());
    }
    assert(join(lane, lane.submit(i::ReadOperation::refresh)).storage.code ==
           i::StorageCode::invalid);
    auto stable = join(lane, lane.submit(i::ReadOperation::inspect));
    assert(stable.storage && stable.snapshot.persona &&
           stable.snapshot.persona->name == "Updated Pal");
    sql(db.get(), "UPDATE pal_personas SET core_policy='[]'; BEGIN EXCLUSIVE");
    auto busy = join(lane, lane.submit(i::ReadOperation::refresh));
    assert(busy.storage.code == i::StorageCode::busy);
    sql(db.get(), "ROLLBACK");
    assert(join(lane, lane.submit(i::ReadOperation::refresh)).storage);
    // A lost watch joins the physical producer before yielding a failure.
    auto pending = lane.submit(i::ReadOperation::refresh);
    assert(pending.failure.ok());
    auto lost = lane.failed_wait(pending.ticket, UV_EIO);
    assert(lost.transport.code == p::Code::io && lost.joined && *lost.joined);
    assert(lane.submit(i::ReadOperation::inspect).failure.code == p::Code::unavailable);
    assert(lane.close().ok() && lane.close().ok());
    auto missing = std::string(path) + ".missing";
    i::ReadLane absent(missing);
    assert(!absent.status().ok() && !absent.storage_status() &&
           ::access(missing.c_str(), F_OK) != 0 && absent.close().ok());
}
