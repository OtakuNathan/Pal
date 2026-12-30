#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dreaming_run.hpp"
#include <openssl/rand.h>

namespace pal::native_v1::dreaming::catalog {
using namespace cache;
using run::text_at;
inline Receipt ok(Json result) {
    return {Status::ok, result.dump()};
}
inline Receipt bad(std::string message) {
    return {Status::invalid, transfer::move(message)};
}
inline Receipt refused(std::string message) {
    return {Status::unavailable, transfer::move(message)};
}
inline Receipt failure(sqlite3* db) {
    auto code = sqlite3_extended_errcode(db);
    if ((code & 255) == SQLITE_CONSTRAINT)
        return {Status::constraint, sqlite3_errmsg(db)};
    return refused("Dreaming catalogue transaction failed (sqlite " + std::to_string(code) + ")");
}
inline bool write(sqlite3* db, char const* sql, std::initializer_list<std::string_view> args) {
    auto stmt = prepare(db, sql);
    return step(stmt.get(), args) == SQLITE_DONE;
}
inline bool setting(sqlite3* db, std::string_view key, std::string value) {
    return write(db, "INSERT OR REPLACE INTO memory_settings(key,value) VALUES (?,?)",
                 {key, value}) &&
           sqlite3_changes(db) == 1;
}
inline std::optional<Json> settings(sqlite3* db) {
    auto stmt = prepare(
        db,
        "SELECT key,value FROM memory_settings WHERE key IN ('dreaming_config','dreaming_next_due','dreaming_schedule')");
    if (!stmt)
        return {};
    Json values = {{"dreaming_config", nullptr},
                   {"dreaming_schedule", nullptr},
                   {"dreaming_next_due", nullptr}};
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto key = text_at(stmt.get(), 0), value = text_at(stmt.get(), 1);
        if (!key || !value)
            return {};
        wire_json::put(&values, *key, *transfer::move(value));
    }
    if (code != SQLITE_DONE)
        return {};
    return values;
}
inline Receipt status(sqlite3* db, std::string source, Json snapshot, std::string id) {
    // Keep report_json opaque. Legacy reports can contain integers wider than uint64.
    Json result = {{"generation_id", source},
                   {"current_configuration", snapshot["dreaming_config"]},
                   {"next_due", snapshot["dreaming_next_due"]},
                   {"active_run_id", nullptr},
                   {"active_configuration", nullptr}};
    auto active = prepare(
        db,
        "SELECT run_id,config_json FROM dreaming_runs WHERE status NOT IN ('completed','failed')");
    int code = step(active.get(), {});
    if (code == SQLITE_ROW) {
        auto run = text_at(active.get(), 0), config = text_at(active.get(), 1);
        if (!run || !config || sqlite3_step(active.get()) != SQLITE_DONE)
            return failure(db);
        wire_json::put(&result, "active_run_id", *run);
        wire_json::put(&result, "active_configuration", *config);
    } else if (code != SQLITE_DONE)
        return failure(db);
    auto query = prepare(
        db,
        id.empty()
            ? "SELECT run_id,status,source_generation,created_at,updated_at,config_json,report_json FROM dreaming_runs ORDER BY created_at DESC LIMIT 1"
            : "SELECT run_id,status,source_generation,created_at,updated_at,config_json,report_json FROM dreaming_runs WHERE run_id=?");
    code = id.empty() ? step(query.get(), {}) : step(query.get(), {id});
    if (code == SQLITE_DONE) {
        wire_json::put(&result, "status", id.empty() ? "idle" : "not_found");
        return ok(transfer::move(result));
    }
    if (code != SQLITE_ROW)
        return failure(db);
    int i = 0;
    for (auto key : {"run_id", "status", "source_generation", "created_at", "updated_at",
                     "configuration", "report"}) {
        if (i == 2 && sqlite3_column_type(query.get(), i) == SQLITE_NULL)
            wire_json::put(&result, key, nullptr);
        else {
            auto field = text_at(query.get(), i);
            if (!field)
                return refused("invalid Dreaming run record");
            wire_json::put(&result, key, *transfer::move(field));
        }
        ++i;
    }
    return ok(transfer::move(result));
}
inline std::string identity() {
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1)
        return {};
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    std::string name = "dream_";
    for (auto c : bytes) {
        constexpr auto hex = "0123456789abcdef";
        name += hex[c >> 4];
        name += hex[c & 15];
    }
    return name;
}
inline Receipt manual(sqlite3* db, std::string source, Json snapshot, Json request) {
    if (!request["resume"].is_boolean() || !request["id"].is_string() ||
        !plan::id(&request["time"]))
        return run::invalid_request();
    auto id = request["id"].get<std::string>(), now = request["time"].get<std::string>();
    if (request["resume"] == false && !id.empty())
        return bad("run_id requires resume");
    if (!request["expected"].is_null() &&
        request["expected"] !=
            Json::parse(snapshot["dreaming_config"].get<std::string>(), nullptr, false))
        return refused("Dreaming configuration changed during admission");
    auto observed = status(db, source, snapshot, id);
    if (observed.status != Status::ok)
        return observed;
    auto row = Json::parse(observed.text, nullptr, false);
    if (!row.is_object())
        return run::failed();
    if (row["status"] == "not_found")
        return ok({{"status", "not_found"}, {"run_id", id}});
    if (!row["active_run_id"].is_null())
        return ok({{"status", "running"}, {"run_id", row["active_run_id"]}});
    auto config = snapshot["dreaming_config"].get<std::string>();
    if (request["resume"] == true && row.contains("run_id")) {
        if (row["status"] == "completed")
            return observed;
        id.assign(row["run_id"].get<std::string>());
        if (row["status"] != "failed" || row["updated_at"] == now)
            return run::stale();
        // Resume creates a new attempt with its own timestamp. No old attempt
        // is permitted to publish a receipt against the fresh reservation.
        if (!write(
                db,
                "UPDATE dreaming_runs SET status='scheduled',report_json='{}',source_generation=?,config_json=?,updated_at=? WHERE run_id=? AND status='failed'",
                {source, config, now, id}) ||
            sqlite3_changes(db) != 1)
            return failure(db);
    } else {
        id.assign(identity());
        if (id.empty())
            return refused("Dreaming run identity unavailable");
        if (!write(
                db,
                "INSERT INTO dreaming_runs(run_id,status,source_generation,config_json,created_at,updated_at) VALUES(?,'scheduled',?,?,?,?)",
                {id, source, config, now, now}) ||
            sqlite3_changes(db) != 1)
            return failure(db);
    }
    return ok({{"status", "reserved"}, {"run_id", id}});
}
inline Receipt reminders(sqlite3* db) {
    auto rows = Json::array();
    auto stmt = prepare(
        db,
        "SELECT run_id,status,report_json FROM dreaming_runs WHERE json_extract(report_json,'$.failure_reminder.scheduled')=0");
    if (!stmt)
        return failure(db);
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto run = text_at(stmt.get(), 0), state = text_at(stmt.get(), 1),
             report = text_at(stmt.get(), 2);
        if (!run || !state || !report)
            return refused("invalid Dreaming failure reminder");
        rows.push_back({{"run_id", *run}, {"status", *state}, {"report_json", *report}});
    }
    if (code != SQLITE_DONE)
        return failure(db);
    return ok(transfer::move(rows));
}
inline Receipt project(sqlite3* db, Json input) {
    if (!plan::id(&input["id"]) ||
        (input["status"] != "failed" && input["status"] != "completed") ||
        !plan::id(&input["prior"]) || !plan::id(&input["report"]))
        return run::invalid_request();
    auto raw = input["report"].get<std::string>();
    if (!Json::parse(raw, nullptr, false).is_object())
        return run::invalid_request();
    if (!write(
            db,
            "UPDATE dreaming_runs SET report_json=? WHERE run_id=? AND status=? AND report_json=?",
            {raw, input["id"].get<std::string>(), input["status"].get<std::string>(),
             input["prior"].get<std::string>()}))
        return failure(db);
    return ok(sqlite3_changes(db) == 1);
}
inline bool valid_config(Json const* config) {
    if (!config->is_object() || config->size() != 12)
        return false;
    for (auto field : {"cron", "timezone", "endpoint_id", "review_endpoint_id"})
        if (!config->contains(field) || !(*config)[field].is_string())
            return false;
    for (auto field : {"neighbors", "max_group_members", "max_clusters_per_request", "input_tokens",
                       "output_tokens", "retention_days"})
        if (!config->contains(field) || !(*config)[field].is_number_integer() ||
            (*config)[field] <= 0)
            return false;
    return config->contains("enabled") && (*config)["enabled"].is_boolean() &&
           config->contains("request_timeout_seconds") &&
           (*config)["request_timeout_seconds"].is_number() &&
           (*config)["request_timeout_seconds"] > 0 && (*config)["max_group_members"] >= 2 &&
           (*config)["max_clusters_per_request"] <= 3 && (*config)["retention_days"] >= 7;
}
inline bool schedule_matches(Json const* config, Json snapshot) {
    if (!plan::id(&snapshot["dreaming_next_due"]))
        return false;
    if (snapshot["dreaming_schedule"].is_null())
        return true;
    if (!snapshot["dreaming_schedule"].is_string())
        return false;
    return Json::parse(snapshot["dreaming_schedule"].get<std::string>(), nullptr, false) ==
           Json::array({(*config)["cron"], (*config)["timezone"]});
}
inline bool advance_clock(sqlite3* db, Json const* config, Json input) {
    if (!plan::id(&input["next"]) || !plan::id(&input["time"]) || input["next"] <= input["time"])
        return false;
    return setting(db, "dreaming_next_due", input["next"].get<std::string>()) &&
           setting(db, "dreaming_schedule",
                   "[" + (*config)["cron"].dump() + ", " + (*config)["timezone"].dump() + "]");
}
inline Receipt configure(sqlite3* db, std::string source, Json snapshot, Json request, bool init) {
    auto* config = &request["config"];
    if (!valid_config(config) || !plan::id(&request["time"]))
        return bad("invalid Dreaming configuration");
    bool seed = snapshot["dreaming_config"].is_null();
    if (!init && seed)
        return refused("missing Dreaming configuration");
    auto previous =
        seed ? *config
             : Json::parse(snapshot["dreaming_config"].get<std::string>(), nullptr, false);
    if (!previous.is_object())
        return refused("invalid stored Dreaming configuration");
    // Older catalogues omit fields that had defaults. Initialization may fill
    // missing fields but must never change an explicitly persisted value.
    if (init && !seed) {
        for (auto it = previous.begin(); it != previous.end(); ++it)
            if (!config->contains(it.key()) || (*config)[it.key()] != it.value())
                return refused("invalid stored Dreaming configuration");
    }
    bool enabled = (*config)["enabled"] == true;
    bool reset = init ? enabled && !schedule_matches(config, snapshot)
                      : (enabled && previous["enabled"] != true) ||
                            previous["cron"] != (*config)["cron"] ||
                            previous["timezone"] != (*config)["timezone"];
    if (!init) {
        if (!request["endpoints"].is_array() || !request["check_endpoints"].is_boolean() ||
            !request["active"].is_string())
            return run::invalid_request();
        for (auto field : {"endpoint_id", "review_endpoint_id"}) {
            if ((request["check_endpoints"] == true || previous[field] != (*config)[field]) &&
                plan::id(&(*config)[field]) &&
                std::find(request["endpoints"].begin(), request["endpoints"].end(),
                          (*config)[field]) == request["endpoints"].end())
                return bad("Unknown or disabled dreaming endpoint: " +
                           (*config)[field].get<std::string>());
        }
    }
    if ((seed || !init || previous != *config) && !setting(db, "dreaming_config", config->dump()))
        return failure(db);
    if (reset && !advance_clock(db, config, request))
        return failure(db);
    if (init)
        return ok(true);
    if (!enabled || reset) {
        using namespace memory::attempt;
        auto failed = advance(State::Scheduled, Event::Rejected);
        if (!failed)
            return run::failed();
        Json reason = {
            {"outcome", "not_started"},
            {"reason", enabled ? "automatic_schedule_changed" : "automatic_schedule_disabled"}};
        if (!write(
                db,
                "UPDATE dreaming_runs SET status=?,report_json=?,updated_at=? WHERE status='scheduled' AND slot IS NOT NULL AND run_id!=?",
                {*failed, reason.dump(), request["time"].get<std::string>(),
                 request["active"].get<std::string>()}))
            return failure(db);
    }
    auto updated = settings(db);
    if (!updated)
        return failure(db);
    return status(db, transfer::move(source), *transfer::move(updated), {});
}
inline Receipt claim(sqlite3* db, std::string source, Json snapshot, Json request) {
    auto config = Json::parse(snapshot["dreaming_config"].get<std::string>(), nullptr, false);
    if (!valid_config(&config))
        return refused("invalid stored Dreaming configuration");
    Json result = {{"due", nullptr}, {"run_id", nullptr}};
    if (config["enabled"] == false ||
        (!request["expected"].is_null() && request["expected"] != config))
        return ok(result);
    if (!plan::id(&request["time"]))
        return run::invalid_request();
    if (!schedule_matches(&config, snapshot)) {
        if (!advance_clock(db, &config, request))
            return failure(db);
        wire_json::put(&result, "due", request["next"]);
        return ok(result);
    }
    if (!plan::id(&request["due_utc"]))
        return bad("invalid Dreaming deadline");
    if (request["due_utc"] > request["time"]) {
        wire_json::put(&result, "due", snapshot["dreaming_next_due"]);
        return ok(result);
    }
    auto active = prepare(
        db, "SELECT 1 FROM dreaming_runs WHERE status NOT IN ('completed','failed') LIMIT 1");
    auto rc = step(active.get(), {});
    if (rc == SQLITE_ROW)
        return ok(result);
    if (rc != SQLITE_DONE)
        return failure(db);
    if (!plan::id(&request["slot"]) || request["slot"] > request["time"])
        return run::invalid_request();
    auto slot = request["slot"].get<std::string>(), now = request["time"].get<std::string>();
    auto existing = prepare(db, "SELECT 1 FROM dreaming_runs WHERE slot=?");
    rc = step(existing.get(), {slot});
    if (rc == SQLITE_DONE) {
        auto id = identity();
        if (id.empty())
            return refused("Dreaming run identity unavailable");
        if (!write(
                db,
                "INSERT INTO dreaming_runs(run_id,slot,status,source_generation,config_json,created_at,updated_at) VALUES(?,?,'scheduled',?,?,?,?)",
                {id, slot, source, config.dump(), now, now}) ||
            sqlite3_changes(db) != 1)
            return failure(db);
        wire_json::put(&result, "run_id", id);
    } else if (rc != SQLITE_ROW)
        return failure(db);
    if (!advance_clock(db, &config, request))
        return failure(db);
    wire_json::put(&result, "due", request["next"]);
    return ok(result);
}
inline Receipt transact(sqlite3* db, Json request) {
    auto head = run::current_generation(db);
    if (head.code == SQLITE_DONE)
        return refused("Dreaming requires the committed sqlite_vec_l3 provider");
    if (head.code != SQLITE_ROW || !head.name || head.name->empty())
        return failure(db);
    auto source = transfer::move(head).name;
    auto op = request["op"];
    if (op == "reminders")
        return reminders(db);
    if (op == "project")
        return project(db, transfer::move(request));
    auto snapshot = settings(db);
    if (!snapshot)
        return failure(db);
    if (op == "settings")
        return ok(std::exchange(*snapshot, {}));
    if (op == "initialize" || op == "configure" || op == "claim") {
        // The calendar adapter runs outside SQLite. Never combine its result
        // with settings or a wakeup changed by another owner in the meantime.
        if (request["basis"] != *snapshot) {
            if (op == "claim")
                return ok({{"due", nullptr}, {"run_id", nullptr}});
            return refused("Dreaming settings changed during calendar calculation");
        }
        if (op != "claim")
            return configure(db, *source, std::exchange(*snapshot, {}), transfer::move(request),
                             op == "initialize");
    }
    if (!plan::id(&((*snapshot)["dreaming_config"])))
        return refused("missing Dreaming configuration");
    if (op == "claim")
        return claim(db, *source, std::exchange(*snapshot, {}), transfer::move(request));
    if (op == "manual")
        return manual(db, *source, std::exchange(*snapshot, {}), transfer::move(request));
    if (op == "status" && request["id"].is_string())
        return status(db, *source, *transfer::move(snapshot), request["id"].get<std::string>());
    return run::invalid_request();
}
inline Receipt transaction(sqlite3* db, bool modifying, Json input) noexcept {
    if (sqlite3_exec(db, modifying ? "BEGIN IMMEDIATE" : "BEGIN", nullptr, nullptr, nullptr) !=
        SQLITE_OK)
        return failure(db);
    auto result = transact(db, transfer::move(input));
    const bool commit_failed = result.status == Status::ok &&
                               sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK;
    auto receipt = commit_failed ? failure(db) : transfer::move(result);
    if (!sqlite3_get_autocommit(db) &&
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr) != SQLITE_OK)
        return refused("Dreaming catalogue rollback failed; durable outcome unknown");
    return receipt;
}
inline Receipt apply(Json input) noexcept {
    if (!plan::id(&input["path"]) || !plan::id(&input["op"]))
        return run::invalid_request();
    bool modifying =
        input["op"] != "settings" && input["op"] != "status" && input["op"] != "reminders";
    auto db = open(input["path"].get<std::string>(), modifying);
    if (!db)
        return refused("Dreaming catalogue unavailable");
    auto receipt = transaction(db.get(), modifying, transfer::move(input));
    return {receipt.status, std::exchange(receipt.text, {})};
}
}
