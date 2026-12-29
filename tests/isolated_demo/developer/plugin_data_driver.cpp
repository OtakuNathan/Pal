#include "plugin_data_lane.hpp"
#include "plugin_dependency.hpp"
#include <cassert>
#include <unistd.h>
#if defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#error Native plugin data fixture requires no exceptions
#endif
namespace d = pal::native_v1::config::plugin_data;
namespace g = pal::native_v1::config::plugin_dependency;
static void dependency_graph() {
    std::vector<g::Node> graph{{"base", {}, {}, true},
                               {"middle", {"base"}, {}, false},
                               {"leaf", {"middle", "missing"}, {"port", "missing"}, true}};
    auto ordered = g::plan({graph, g::Topological{}});
    assert((ordered.code == g::Code::ok &&
            ordered.values == std::vector<std::string>{"base", "middle", "leaf"}));
    assert(ordered.missing.size() == 1 && ordered.missing[0].plugin == "leaf" &&
           ordered.missing[0].dependency == "missing");
    auto attached = g::plan({graph, g::Topological{true}});
    assert((attached.values == std::vector<std::string>{"base", "leaf"}));
    auto closure = g::plan({graph, g::Dependents{"base", true, true}});
    assert((closure.values == std::vector<std::string>{"leaf"}));
    assert(g::plan({graph, g::Dependents{"base", false, true}}).values.empty());
    auto blockers = g::plan({graph, g::Blocked{"leaf", {}}});
    assert((blockers.values == std::vector<std::string>{"missing", "port"}));
    graph[0].plugins.push_back("middle");
    auto cyclic = g::plan({graph, g::Topological{}});
    assert(cyclic.code == g::Code::cycle && cyclic.diagnostic == "base" && cyclic.values.empty());
    auto finite = g::plan({graph, g::Dependents{"base", true, true}});
    assert((finite.code == g::Code::ok && finite.values == std::vector<std::string>{"leaf"}));
    auto duplicate = g::plan({{{"x"}, {"x"}}, g::Topological{}});
    assert(duplicate.code == g::Code::invalid && duplicate.diagnostic == "x");
    std::vector<g::Node> chain;
    for (int i = 0; i < 4096; ++i) {
        auto name = std::to_string(10000 + i);
        chain.push_back(
            {std::move(name), i == 4095 ? std::vector<std::string>{}
                                        : std::vector<std::string>{std::to_string(10001 + i)}});
    }
    auto deep = g::plan({std::move(chain), g::Topological{}});
    assert(deep.code == g::Code::ok && deep.values.size() == 4096 &&
           deep.values.front() == "14095" && deep.values.back() == "10000");
}
int main() {
    dependency_graph();
    char path[] = "/tmp/pal-plugin-data-XXXXXX";
    auto fd = mkstemp(path);
    assert(fd >= 0 && close(fd) == 0);
    sqlite3* raw = nullptr;
    assert(sqlite3_open(path, &raw) == SQLITE_OK);
    assert(
        sqlite3_exec(
            raw,
            "CREATE TABLE plugin_bundles(plugin_id TEXT PRIMARY KEY,entrypoint TEXT NOT NULL,version TEXT NOT NULL,"
            "filesystem_path TEXT NOT NULL,enabled INTEGER NOT NULL,attached INTEGER NOT NULL,config_blob TEXT NOT NULL,last_load_status TEXT NOT NULL,"
            "last_error TEXT,created_at TEXT NOT NULL,updated_at TEXT NOT NULL);"
            "CREATE TABLE pal_runtime_settings(setting_key TEXT PRIMARY KEY,setting_value TEXT NOT NULL,updated_at TEXT NOT NULL);",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    {
        d::Lane lane(path);
        assert(lane.status().ok());
        auto result =
            lane.apply(d::Discover{"fixture", "unresolved", "v1", "local-record", "t1", false});
        assert(result.status.ok() && result.status.extent == d::Extent::committed &&
               result.rows.size() == 1);
        assert(!result.rows[0].enabled && !result.rows[0].attached &&
               result.rows[0].config == "{}");
        result = lane.apply(d::Config{
            "fixture", "t2", R"({"opaque":123456789012345678901234567890,"label":"中文"})"});
        assert(result.status.ok() &&
               result.rows[0].config.find("123456789012345678901234567890") != std::string::npos);
        auto config = result.rows[0].config;
        result = lane.apply(d::LoadStatus{"fixture", "t3", "fixture_error", "bounded diagnostic"});
        assert(result.status.ok() && result.rows[0].error == "bounded diagnostic");
        result = lane.apply(d::Discover{"fixture", "new-record", "v2", "local-record", "t4", true});
        assert(result.status.ok() && result.rows[0].created == "t1" && !result.rows[0].enabled &&
               result.rows[0].config == config && result.rows[0].load_status == "fixture_error" &&
               result.rows[0].error == "bounded diagnostic");
        assert(lane.apply(d::List{true}).rows.empty());
        result = lane.apply(d::Enabled{"fixture", "t5", true});
        assert(result.status.ok() && result.rows[0].enabled);
        result = lane.apply(d::Attached{"fixture", "t6", true});
        assert(result.status.ok() && result.rows[0].attached &&
               result.rows[0].load_status == "attached");
        result = lane.apply(d::Enabled{"fixture", "t7", false});
        assert(result.status.ok() && !result.rows[0].enabled && result.rows[0].attached &&
               result.rows[0].load_status == "disabled");
        // A malformed post-update row cannot become a committed success.
        assert(
            sqlite3_exec(
                raw,
                "CREATE TRIGGER bad_config AFTER UPDATE ON plugin_bundles BEGIN UPDATE plugin_bundles SET config_blob='[]' WHERE plugin_id=NEW.plugin_id; END",
                nullptr, nullptr, nullptr) == SQLITE_OK);
        result = lane.apply(d::Attached{"fixture", "t8", false});
        assert(!result.status.ok() && result.status.extent == d::Extent::rolled_back);
        assert(sqlite3_exec(raw, "DROP TRIGGER bad_config", nullptr, nullptr, nullptr) ==
               SQLITE_OK);
        result = lane.apply(d::Get{"fixture"});
        assert(result.status.ok() && result.rows[0].attached && result.rows[0].config == config &&
               result.rows[0].updated == "t7");
        assert(lane.apply(d::PreferenceSet{"plugin.retained:fixture", "t9", config}).status.ok());
        result = lane.apply(d::PreferenceGet{"plugin.retained:fixture"});
        assert(result.status.ok() && result.preference == config);
        assert(!lane.apply(d::PreferenceGet{"unrelated-setting"}).status.ok());
        assert(lane.apply(d::PreferenceDelete{"plugin.retained:fixture"}).status.ok());
        assert(!lane.apply(d::PreferenceGet{"plugin.retained:fixture"}).preference);
        assert(lane.apply(d::Remove{"fixture"}).status.ok());
        assert(lane.apply(d::List{false}).rows.empty());
    }
    assert(sqlite3_close(raw) == SQLITE_OK);
    assert(unlink(path) == 0);
    d::Lane absent(path);
    assert(!absent.status().ok() && access(path, F_OK) != 0);
}
