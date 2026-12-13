#include "role_settings.hpp"
#include "role_endpoint_view.hpp"
#ifdef PAL_NATIVE_ROLE_SETTINGS_LANE
#include "role_data_lane.hpp"
#include <thread>
#endif
#include <unistd.h>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) && (defined(__EXCEPTIONS) || defined(_CPPUNWIND))
#error Settings store must compile without exceptions
#endif
using namespace pal::native_v1::model::settings;
int main() {
    char filename[] = "/tmp/pal-settings-test-XXXXXX";
    auto fd = mkstemp(filename);
    if (fd < 0)
        return 1;
    close(fd);
    struct Cleanup {
        char const* path;
        ~Cleanup() {
            unlink(path);
        }
    } cleanup{filename};
    sqlite3* raw = nullptr;
    auto opened = sqlite3_open(filename, &raw);
    detail::Database db(raw);
    if (opened != SQLITE_OK)
        return 2;
    if (sqlite3_exec(
            db.get(),
            "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY, setting_value TEXT NOT NULL, updated_at TEXT NOT NULL)",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 3;
    Store store;
    if (!store.configure({filename}) || store.read({{Kind::active, ""}}).value)
        return 4;
    if (store.commit({std::nullopt, "a", "low", "stamp"}).extent != Extent::committed)
        return 5;
    if (store.read({{Kind::active, ""}}).value != "a" ||
        store.read({{Kind::effort, "a"}}).value != "low")
        return 6;
    auto stale = store.commit({std::string("wrong"), "b", "high", "stamp"});
    if (stale.code != Code::stale || stale.extent != Extent::not_applied ||
        store.read({{Kind::effort, "b"}}).value)
        return 7;
    if (sqlite3_exec(
            db.get(),
            "CREATE TRIGGER refuse_test BEFORE UPDATE ON pal_runtime_settings WHEN NEW.setting_key='active_llm_endpoint_id' "
            "AND NEW.setting_value='b' BEGIN SELECT RAISE(ABORT,'test failure'); END",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 8;
    auto failed = store.commit({std::string("a"), "b", "high", "stamp"});
    if (failed.code != Code::storage || failed.extent != Extent::not_applied ||
        store.read({{Kind::active, ""}}).value != "a" || store.read({{Kind::effort, "b"}}).value)
        return 9;
    if (store
            .write({{Kind::active, ""},
                    " \xe3\x80\x80"
                    "a\xc2\xa0",
                    "stamp"})
            .extent != Extent::committed)
        return 10;
    if (store.commit({std::string("a"), "c", "high", "stamp"}).extent != Extent::committed ||
        store.read({{Kind::active, ""}}).value != "c")
        return 11;
    auto batch = store.batch({{}, {{"reminder", "on"}, {"lead", "90"}}, "stamp"});
    if (batch.extent != Extent::committed || store.read({{Kind::literal, "lead"}}).value != "90")
        return 12;
    auto conflict = store.batch({{{"reminder", std::string("off")}}, {{"lead", "30"}}, "stamp"});
    if (conflict.code != Code::stale || store.read({{Kind::literal, "lead"}}).value != "90")
        return 13;
    auto snapshot = store.snapshot({{"missing", "lead", "reminder"}, {}, {}});
    if (!snapshot.storage || snapshot.storage.extent != Extent::not_applied ||
        !snapshot.previous.empty() || snapshot.current.size() != 3 ||
        snapshot.current[0].key != "missing" || snapshot.current[0].value ||
        snapshot.current[1].value != "90" || snapshot.current[2].value != "on")
        return 34;
    auto changed_settings = store.snapshot(
        {{"lead", "reminder", "missing"}, {{"lead", "120"}, {"reminder", "off"}}, "change"});
    if (!changed_settings.storage || changed_settings.storage.extent != Extent::committed ||
        changed_settings.previous.size() != 3 || changed_settings.current.size() != 3 ||
        changed_settings.previous[0].value != "90" || changed_settings.current[0].value != "120" ||
        changed_settings.previous[1].value != "on" || changed_settings.current[1].value != "off" ||
        changed_settings.current[2].value)
        return 35;
    if (store.snapshot({{"lead", "lead"}, {}, {}}).storage.code != Code::invalid ||
        store.snapshot({{"lead"}, {{"missing", "value"}}, "change"}).storage.code !=
            Code::invalid ||
        store.snapshot({{"lead"}, {{"lead", "60"}, {"lead", "70"}}, "change"}).storage.code !=
            Code::invalid ||
        store.snapshot({{"lead"}, {{"lead", "60"}}, ""}).storage.code != Code::invalid)
        return 36;
    if (sqlite3_exec(
            db.get(),
            "CREATE TRIGGER snapshot_refuse BEFORE UPDATE ON pal_runtime_settings WHEN NEW.setting_key='reminder' "
            "BEGIN SELECT RAISE(ABORT,'refused patch'); END",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 37;
    auto refused_patch =
        store.snapshot({{"lead", "reminder"}, {{"lead", "30"}, {"reminder", "on"}}, "change"});
    if (refused_patch.storage.code != Code::storage ||
        refused_patch.storage.extent != Extent::not_applied || !refused_patch.previous.empty() ||
        !refused_patch.current.empty() || store.read({{Kind::literal, "lead"}}).value != "120")
        return 38;
    if (sqlite3_exec(
            db.get(),
            "CREATE TRIGGER snapshot_transform AFTER UPDATE ON pal_runtime_settings WHEN NEW.setting_key='lead' "
            "BEGIN UPDATE pal_runtime_settings SET setting_value='180' WHERE setting_key='lead'; END",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 39;
    auto transformed = store.snapshot({{"lead"}, {{"lead", "60"}}, "change"});
    if (!transformed.storage || transformed.current.size() != 1 ||
        transformed.current[0].value != "180" || transformed.previous[0].value != "120")
        return 40;
    if (sqlite3_exec(
            db.get(),
            "CREATE TRIGGER snapshot_invalid AFTER UPDATE ON pal_runtime_settings WHEN NEW.setting_key='missing' "
            "BEGIN UPDATE pal_runtime_settings SET setting_value=CAST(X'FF' AS TEXT) WHERE setting_key='missing'; END;"
            "INSERT INTO pal_runtime_settings VALUES('missing','valid','stamp')",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 41;
    auto invalid_patch = store.snapshot({{"missing"}, {{"missing", "candidate"}}, "change"});
    if (invalid_patch.storage.code != Code::invalid ||
        invalid_patch.storage.extent != Extent::not_applied || !invalid_patch.current.empty() ||
        store.read({{Kind::literal, "missing"}}).value != "valid")
        return 42;

    if (sqlite3_exec(
            db.get(),
            "CREATE TABLE llm_endpoints(endpoint_id TEXT PRIMARY KEY,provider TEXT,model_id TEXT,display_name TEXT,wire_shape TEXT,transport TEXT,"
            "base_url TEXT,auth_kind TEXT,credential_ref TEXT,context_window INTEGER,max_output_tokens INTEGER,thinking_levels_blob TEXT,"
            "default_thinking_level TEXT,supports_tools INTEGER,supports_streaming INTEGER,supports_vision INTEGER,input_modalities_blob TEXT,"
            "output_modalities_blob TEXT,priority INTEGER,enabled INTEGER,capabilities_blob TEXT,notes TEXT);"
            "INSERT INTO llm_endpoints VALUES('openai-a','openai','a',NULL,'openai_response','http','https://example.invalid','api_key_ref','fixture',"
            "NULL,1000,'[\"off\"]','off',1,1,0,'[\"text\"]','[\"text\"]',2,1,'{}',NULL);"
            "INSERT INTO llm_endpoints VALUES('openai-b','openai','b','name','openai_response','http','https://example.invalid','api_key_ref','fixture',"
            "2000,NULL,'[\"off\"]','off',1,1,0,'[]','[]',1,0,'{}',NULL);",
            nullptr, nullptr, nullptr) != SQLITE_OK)
        return 14;
    namespace role = pal::native_v1::model::role_read;
    if (!store.write({{Kind::effort, "openai-a"}, "off", "fixture"}))
        return 45;
    const role::Owner role_data(1, filename);
    if (!role_data.status())
        return 46;
    auto captured = role_data.capture();
    if (!captured.catalogue || !captured.settings.storage || captured.catalogue.rows.size() != 1 ||
        captured.catalogue.rows[0].endpoint_id != "openai-a" ||
        !captured.settings.previous.empty() || captured.settings.current.size() != 2 ||
        captured.settings.current[0].key != "active_llm_endpoint_id" ||
        captured.settings.current[0].value != store.read({{Kind::active, ""}}).value ||
        captured.settings.current[1].key != "think_level:openai-a" ||
        captured.settings.current[1].value != "off")
        return 47;
    if (role_data.catalog(false).rows.size() != 2 ||
        role_data.setting("think_level:openai-a").value != "off" ||
        role_data.setting("missing-role-fixture").value)
        return 48;
    auto exact = role_data.observe_endpoint("openai-b", false, true);
    if (exact.catalogue.code != Code::ok || exact.catalogue.rows.size() != 1 ||
        exact.catalogue.rows.front().endpoint_id != "openai-b" ||
        exact.catalogue.rows.front().enabled || !exact.settings.storage ||
        exact.settings.current.size() != 1 ||
        exact.settings.current.front().key != "active_llm_endpoint_id" ||
        exact.settings.current.front().value != captured.settings.current.front().value)
        return 69;
    auto alias_inventory = role_data.observe_endpoint("openai-a", true, false);
    if (alias_inventory.catalogue.code != Code::ok || alias_inventory.catalogue.rows.size() != 2 ||
        !alias_inventory.settings.storage || !alias_inventory.settings.current.empty())
        return 70;
    auto absent = role_data.observe_endpoint("missing'endpoint", false, false);
    if (absent.catalogue.code != Code::ok || !absent.catalogue.rows.empty() ||
        !absent.settings.storage || !absent.settings.current.empty())
        return 71;
    namespace view = pal::native_v1::model::role_endpoint_view;
    view::Owner catalogue(
        1, {{{"text", false, 200, 1000}, {"vision", true, {}, 400}, {"unbounded", false, {}, {}}}});
    if (catalogue.status() != view::Code::ok || catalogue.lookup("text", false).index != 0 ||
        catalogue.lookup("text", true).index ||
        catalogue.lookup("vision", true).limit != view::Limit::context ||
        catalogue.lookup("absent", false).index)
        return 72;
    if (catalogue.output({"text", 250, 4096}).value != 200 ||
        catalogue.output({"vision", {}, 4096}).value != 400 ||
        catalogue.output({"unbounded", {}, 4096}).value != 4096 ||
        catalogue.output({"absent", 100000, 4096}).value != 65535 ||
        catalogue.output({"absent", 0, 4096}).code != view::Code::invalid)
        return 73;
    view::Owner duplicate(1, {{{"text", false, {}, {}}, {"text", true, {}, {}}}});
    if (duplicate.status() != view::Code::invalid ||
        duplicate.lookup("text", false).code != view::Code::invalid)
        return 74;
    using OS = view::OverrideSource;
    if (view::select_override({true, "", "64"}).source != OS::unchanged ||
        view::select_override({true, "10000000000000000000000001", "10000000000000000000000000"})
                .source != OS::context ||
        view::select_override({true, "10000000000000000000000001", ""}).source != OS::requested ||
        view::select_override({true, "a", "a"}).source != OS::requested ||
        view::select_override({true, "ff", "100"}).source != OS::requested ||
        view::select_override({true, "01", ""}).code != view::Code::invalid ||
        view::select_override({true, "xyz", ""}).code != view::Code::invalid ||
        view::select_override({false}).code != view::Code::invalid)
        return 75;
    namespace local = pal::native_v1::model::role_settings;
    using Op = local::Operation;
    local::Owner settings;
    if (!settings.configure(filename).ok())
        return 49;
    if (!settings.apply({Op::initialize, 0, "", {}, captured.settings.current}).status.ok())
        return 50;
    if (settings.apply({Op::get, 0, "think_level:openai-a"}).value != "off")
        return 51;
    auto outer = settings.apply({Op::begin});
    if (!outer.status.ok() || !outer.ticket)
        return 52;
    if (settings.apply({Op::set, 0, "think_level:openai-a", std::string("wrong")}).status.code !=
        Code::busy)
        return 53;
    if (!settings.apply({Op::set, outer.ticket, "think_level:openai-a", std::string("outer")})
             .status.ok())
        return 54;
    auto inner = settings.apply({Op::begin, outer.ticket});
    if (!inner.status.ok() || inner.ticket == outer.ticket)
        return 55;
    if (settings.apply({Op::commit, outer.ticket}).status.code != Code::stale)
        return 56;
    if (!settings.apply({Op::set, inner.ticket, "think_level:openai-a", std::string("inner")})
             .status.ok())
        return 57;
    if (!settings.apply({Op::rollback, inner.ticket}).status.ok() ||
        settings.apply({Op::get, outer.ticket, "think_level:openai-a"}).value != "outer")
        return 58;
    if (!settings.apply({Op::commit, outer.ticket}).status.ok() ||
        settings.apply({Op::get, 0, "think_level:openai-a"}).value != "outer" ||
        role_data.setting("think_level:openai-a").value != "off")
        return 59;
    if (!settings.apply({Op::refresh}).status.ok() ||
        settings.apply({Op::get, 0, "think_level:openai-a"}).value != "off")
        return 60;
    if (!settings.apply({Op::erase, 0, "think_level:openai-a"}).existed ||
        settings.apply({Op::get, 0, "think_level:openai-a"}).value ||
        role_data.setting("think_level:openai-a").value != "off")
        return 61;
    namespace effort = pal::native_v1::model::policy;
    local::EffortEntry effort_entry{"openai-a", {"off", "high"}, {}, "high"};
    local::EffortEntry invalid_entry{"openai-b", {"bad"}, {}, "off"};
    if (!settings
             .apply({Op::set, 0, "think_level:openai-a",
                     std::string("\xc2\xa0"
                                 "OFF"
                                 "\xe3\x80\x80")})
             .status.ok())
        return 76;
    auto exact_effort = settings.resolve_efforts({true, 0, true, {effort_entry}});
    if (!exact_effort.status.ok() || exact_effort.decisions.size() != 1 ||
        exact_effort.decisions[0].effective != "off" || exact_effort.decisions[0].needs_persistence)
        return 77;
    if (!settings.apply({Op::set, 0, "think_level:openai-a", std::string("unknown")}).status.ok())
        return 78;
    auto partial =
        settings.resolve_efforts({true, 0, true, {effort_entry, invalid_entry, effort_entry}});
    if (!partial.status.ok() || partial.decisions.size() != 2 ||
        partial.decisions[0].effective != "high" ||
        partial.decisions[1].code != effort::EffortSettingCode::invalid_declaration ||
        settings.apply({Op::get, 0, "think_level:openai-a"}).value != "high" ||
        role_data.setting("think_level:openai-a").value != "off")
        return 79;
#ifdef PAL_NATIVE_ROLE_SETTINGS_LANE
    {
        using Lane = pal::native_v1::model::role_data::Lane;
        namespace usage = pal::native_v1::model::usage;
        Lane lane(filename);
        if (!lane.status().ok() ||
            !lane.apply({Op::initialize, 0, "", {}, captured.settings.current}).status.ok())
            return 62;
        if (lane.apply_usage(usage::ReadSnapshot{}).code != usage::Code::unavailable ||
            !lane.apply_usage(usage::Configure{"role", "fixture"}).accepted)
            return 66;
        auto tx = lane.apply({Op::begin});
        if (!tx.status.ok() || !tx.ticket)
            return 63;
        if (lane.resolve_efforts({true, 0, true, {effort_entry}}).status.code != Code::busy)
            return 80;
        if (!lane.apply({Op::set, tx.ticket, "think_level:openai-a", std::string("bad")})
                 .status.ok())
            return 81;
        auto repair = lane.resolve_efforts({true, tx.ticket, true, {effort_entry}});
        if (!repair.status.ok() || repair.decisions.size() != 1 ||
            repair.decisions[0].effective != "high")
            return 82;
        auto refused = Code::ok;
        bool usage_accepted = false;
        std::thread outsider([&] {
            refused = lane.apply({Op::set, 0, "private", std::string("outside")}).status.code;
            usage_accepted =
                lane
                    .apply_usage(usage::Attempt{
                        {"openai-a", "fixture", "fixture"}, "physical", true, false, {41}, 0.})
                    .accepted;
        });
        outsider.join();
        if (refused != Code::busy || !usage_accepted ||
            !lane.apply({Op::rollback, tx.ticket}).status.ok())
            return 64;
        if (lane
                .apply_usage(usage::Attempt{
                    {"openai-a", "fixture", "fixture"}, "physical", true, false, {41}, 0.})
                .accepted)
            return 67;
        auto observed = lane.apply_usage(usage::ReadSnapshot{});
        if (observed.code != usage::Code::ok || !observed.snapshot ||
            observed.snapshot->total.input_tokens != 41 ||
            observed.snapshot->total.provider_response_count != 1 ||
            observed.snapshot->by_endpoint.size() != 1)
            return 68;
        if (!lane.apply({Op::set, 0, "private", std::string("local")}).status.ok() ||
            lane.apply({Op::get, 0, "private"}).value != "local" ||
            role_data.setting("private").value)
            return 65;
    } // the FF lane joins its owner before this private database is closed
#endif
    auto enabled = store.catalog({true});
    if (!enabled || enabled.rows.size() != 1 || enabled.rows[0].endpoint_id != "openai-a" ||
        enabled.rows[0].context_window || enabled.rows[0].max_output_tokens != 1000)
        return 15;
    auto all = store.catalog({false});
    if (!all || all.rows.size() != 2 || all.rows.front().endpoint_id != "openai-b" ||
        all.rows.front().enabled)
        return 16;
    auto first = store.catalog_revision({true, {}});
    if (first.code != Code::ok || first.rows.size() != 1 || !first.rows[0].changed)
        return 30;
    auto key = first.rows[0].key;
    auto warm = store.catalog_revision({true, {key}});
    if (warm.code != Code::ok || warm.rows.size() != 1 || warm.rows[0].changed ||
        warm.rows[0].key.token != key.token)
        return 31;
    if (sqlite3_exec(db.get(), "UPDATE llm_endpoints SET notes='new' WHERE endpoint_id='openai-a'",
                     nullptr, nullptr, nullptr) != SQLITE_OK)
        return 32;
    auto changed = store.catalog_revision({true, {key}});
    if (changed.code != Code::ok || changed.rows.size() != 1 || !changed.rows[0].changed ||
        changed.rows[0].key.token == key.token)
        return 33;
    if (sqlite3_exec(db.get(),
                     "UPDATE llm_endpoints SET priority='bad' WHERE endpoint_id='openai-a'",
                     nullptr, nullptr, nullptr) != SQLITE_OK)
        return 17;
    auto invalid = store.catalog({true});
    if (invalid.code != Code::invalid || !invalid.rows.empty())
        return 18;
}
