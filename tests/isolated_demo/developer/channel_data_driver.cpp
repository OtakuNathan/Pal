#include "endpoint_data_lane.hpp"
#include "endpoint_configuration.hpp"
#include <cassert>
#include <unistd.h>
#include <thread>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Channel data driver must be exception-disabled
#endif
namespace d = pal::native_v1::channel::endpoint_data;
int main() {
    char path[] = "/tmp/pal-channel-data-XXXXXX";
    auto fd = mkstemp(path);
    assert(fd >= 0 && close(fd) == 0);
    sqlite3* raw = nullptr;
    assert(sqlite3_open(path, &raw) == SQLITE_OK);
    assert(sqlite3_exec(raw, pal::native_v1::channel::configuration::schema, nullptr, nullptr,
                        nullptr) == SQLITE_OK);
    {
        d::Lane lane(path);
        assert(lane.status().ok());
        d::Patch first{"fixture", "t1"};
        first.kind = "unmounted";
        first.binding = "private-record";
        first.max_chars.emplace(123);
        first.parse_mode.emplace("plain");
        first.metadata = R"({"opaque":123456789012345678901234567890,"nested":{"old":true}})";
        auto created = lane.apply(std::move(first));
        assert(created.status.ok() && created.status.extent == d::Extent::committed &&
               created.rows.size() == 1);
        assert(created.rows[0].enabled && created.rows[0].preserve && !created.rows[0].typing &&
               created.rows[0].max_chars == 123);
        d::Owner owner;
        assert(owner.configure(path).ok());
        pal::native_v1::channel::AuthPatch auth{R"({"credential":"test"})"};
        assert(!owner.set_auth("fixture", "other", "a", auth).status.ok());
        auto written = owner.set_auth("fixture", "unmounted", "a", auth);
        assert(written.status.ok() && written.changed && written.undo &&
               written.undo->previous == created.rows[0].metadata);
        assert(!owner.set_auth("fixture", "unmounted", "b", auth).changed);
        assert(owner.set_auth("fixture", "unmounted", "c", *written.undo).status.ok());
        assert(owner.set_auth("fixture", "unmounted", "d", *written.undo).status.code ==
               d::Code::busy);
        assert(
            sqlite3_exec(
                raw,
                "CREATE TRIGGER no_auth BEFORE UPDATE OF binding_metadata ON channel_endpoints BEGIN SELECT RAISE(IGNORE); END",
                nullptr, nullptr, nullptr) == SQLITE_OK);
        auto auth_refused = owner.set_auth("fixture", "unmounted", "e", auth);
        assert(!auth_refused.status.ok() && auth_refused.status.extent == d::Extent::rolled_back &&
               !auth_refused.undo);
        assert(sqlite3_exec(raw, "DROP TRIGGER no_auth", nullptr, nullptr, nullptr) == SQLITE_OK);
        d::Patch change{"fixture", "t2"};
        change.enabled = false;
        change.max_chars.emplace();
        change.parse_mode.emplace();
        auto changed = lane.apply(std::move(change));
        assert(changed.status.ok() && changed.rows.size() == 1 && !changed.rows[0].enabled &&
               !changed.rows[0].max_chars && !changed.rows[0].parse_mode);
        assert(changed.rows[0].created == "t1" &&
               changed.rows[0].metadata == created.rows[0].metadata);
        assert(lane.apply(d::List{{}, true}).rows.empty());
        auto found = lane.apply(d::Find{"unmounted", "private-record"});
        assert(found.status.ok() && found.rows.size() == 1 && found.rows[0].id == "fixture");
        d::Patch conflict{"another", "t3"};
        conflict.kind = "unmounted";
        conflict.binding = "private-record";
        auto duplicate = lane.apply(std::move(conflict));
        assert(!duplicate.status.ok() && duplicate.status.extent == d::Extent::rolled_back &&
               lane.apply(d::List{{}, false}).rows.size() == 1);
        auto merged =
            lane.apply(d::Merge{"fixture", "t4", R"({"nested":{"new":false},"extra":"茶"})"});
        assert(
            merged.status.ok() &&
            merged.rows[0].metadata ==
                R"({"opaque":123456789012345678901234567890,"nested":{"new":false},"extra":"茶"})");
        d::Reply one, two;
        std::thread a([&] { one = lane.apply(d::Merge{"fixture", "t5", R"({"first":1})"}); });
        std::thread b([&] { two = lane.apply(d::Merge{"fixture", "t6", R"({"second":2})"}); });
        a.join();
        b.join();
        assert(one.status.ok() && two.status.ok());
        auto observed = lane.apply(d::Get{"fixture"});
        assert(observed.rows[0].metadata.find("\"first\":1") != std::string::npos &&
               observed.rows[0].metadata.find("\"second\":2") != std::string::npos);
        auto off = lane.apply(d::Attached{"fixture", "t7", "detached"});
        assert(off.status.ok() && off.rows[0].detached == "detached");
        assert(
            sqlite3_exec(
                raw,
                "CREATE TRIGGER invalid_endpoint AFTER UPDATE ON channel_endpoints BEGIN UPDATE channel_endpoints SET binding_metadata='[]' WHERE endpoint_id=NEW.endpoint_id; END",
                nullptr, nullptr, nullptr) == SQLITE_OK);
        auto refused = lane.apply(d::Attached{"fixture", "t8", {}});
        assert(!refused.status.ok() && refused.status.extent == d::Extent::rolled_back);
        assert(sqlite3_exec(raw, "DROP TRIGGER invalid_endpoint", nullptr, nullptr, nullptr) ==
               SQLITE_OK);
        auto after = lane.apply(d::Get{"fixture"});
        assert(after.rows[0].updated == "t7" &&
               after.rows[0].metadata == observed.rows[0].metadata &&
               after.rows[0].detached == "detached");
        auto on = lane.apply(d::Attached{"fixture", "t9", {}});
        assert(on.status.ok() && !on.rows[0].detached);
    }
    assert(sqlite3_close(raw) == SQLITE_OK);
    assert(unlink(path) == 0);
    d::Lane absent(path);
    assert(!absent.status().ok() && access(path, F_OK) != 0);
}
