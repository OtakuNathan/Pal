#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_cache.hpp"
#include "pal_native/utf8_validate.hpp"
#include "../history/dreaming_attempt.hpp"

namespace pal::native_v1::dreaming::run {
using namespace cache;
using namespace memory::attempt;
inline Receipt failed() {
    return {Status::unavailable, "Dreaming attempt transaction failed"};
}
inline Receipt stale() {
    return {Status::unavailable, "Dreaming run changed before handoff"};
}
inline Receipt invalid_request() {
    return {Status::invalid, "invalid Dreaming attempt request"};
}
inline std::optional<std::string> text_at(sqlite3_stmt* stmt, int index) {
    auto col = sqlite::column_text(stmt, index);
    if (!col.value || !utf8::valid_utf8(*col.value))
        return {};
    return transfer::move(col).value;
}
struct Generation {
    int code;
    std::optional<std::string> name;
};
inline Generation current_generation(sqlite3* db) noexcept {
    auto head = prepare(
        db,
        "SELECT generation_id FROM memory_head JOIN generation_bindings USING(generation_id) WHERE singleton=1 AND provider_id='sqlite_vec_l3'");
    int rc = step(head.get(), {});
    if (rc != SQLITE_ROW)
        return {rc, {}};
    Generation result{rc, {}};
    if (auto name = text_at(head.get(), 0))
        result.name.emplace(*transfer::move(name));
    return result;
}
inline Receipt apply(Action action, Json input) noexcept {
    if (!plan::id(&input["path"]))
        return invalid_request();
    auto path = input["path"].get<std::string>();
    auto db = open(path, action != Action::scheduled);
    if (!db || sqlite3_exec(db.get(), action == Action::scheduled ? "BEGIN" : "BEGIN IMMEDIATE",
                            nullptr, nullptr, nullptr) != SQLITE_OK)
        return failed();
    auto head = current_generation(db.get());
    if (head.code == SQLITE_DONE)
        return {Status::unavailable, "Dreaming requires the committed sqlite_vec_l3 provider"};
    if (head.code != SQLITE_ROW || !head.name)
        return failed();
    auto source = transfer::move(head).name;
    auto target = input["attempt"];
    bool recover = action == Action::reject && target.is_null();
    if (!recover && (!target.is_object() || !plan::id(&target["run_id"])))
        return invalid_request();
    std::optional<std::string> id, phase, generation, captured, stamp, prior;
    bool found = false;
    {
        auto query = prepare(
            db.get(),
            recover
                ? "SELECT run_id,status,source_generation,config_json,updated_at,report_json FROM dreaming_runs WHERE status NOT IN ('completed','failed') LIMIT 1"
                : "SELECT run_id,status,source_generation,config_json,updated_at,report_json FROM dreaming_runs WHERE run_id=?");
        auto rc = recover ? step(query.get(), {})
                          : step(query.get(), {target["run_id"].get<std::string>()});
        if (rc != SQLITE_DONE && rc != SQLITE_ROW)
            return failed();
        found = rc == SQLITE_ROW;
        if (found) {
            auto take = [row = query.get()](int index, std::optional<std::string>* out) {
                if (auto value = text_at(row, index))
                    out->emplace(*transfer::move(value));
            };
            take(0, &id);
            take(1, &phase);
            take(2, &generation);
            take(3, &captured);
            take(4, &stamp);
            take(5, &prior);
        }
    }
    if (found && (!id || !phase || !stamp || !prior))
        return failed();
    if (action == Action::scheduled) {
        if (!found || *phase != "scheduled" || generation != source || !captured)
            return {Status::unavailable, "Dreaming run no longer admitted"};
        return {Status::ok, Json::array({*id, *source, *captured, *stamp}).dump()};
    }
    if (!plan::id(&input["time"]))
        return invalid_request();
    auto time = input["time"].get<std::string>();
    std::string raw;
    auto before = State::Scheduled;
    Event event;
    if (action == Action::record) {
        if (!found || *phase != "scheduled" || generation != source || !captured ||
            target["source"] != *source || target["captured"] != *captured ||
            target["updated_at"] != *stamp)
            return stale();
        if (!plan::id(&input["report"]))
            return invalid_request();
        raw.assign(input["report"].get<std::string>());
        auto report = Json::parse(raw, nullptr, false);
        if (!report.is_object())
            return invalid_request();
        if (report["outcome"] == "merged") {
            if (report["review_attempt"] != *stamp)
                return stale();
            event = Event::Reviewed;
        } else if (report["outcome"] == "no_changes") {
            event = Event::NoChanges;
        } else
            return invalid_request();
    } else {
        if (!found || *phase == "completed" || *phase == "failed")
            return {Status::ok, {}};
        auto report = Json::parse(*prior, nullptr, false);
        if (!report.is_object() || !input["error"].is_string())
            return failed();
        // A pre-cutover abandoned row may contain a legacy phase. Recovery
        // can only reject it, never resume it or accept a publication.
        if (!recover) {
            if (!generation || target["source"] != *generation || !plan::id(&target["updated_at"]))
                return {Status::ok, {}};
            bool handoff = input["publication"] == true;
            if (*phase == "publishing") {
                if (!handoff || report["review_attempt"] != target["updated_at"])
                    return {Status::ok, {}};
            } else if (*phase != "scheduled" || target["updated_at"] != *stamp ||
                       (!handoff && (!captured || target["captured"] != *captured)))
                return {Status::ok, {}};
        }
        if (*phase == "publishing")
            before = State::Publishing;
        event = Event::Rejected;
        wire_json::put(&report, "outcome", "failed");
        wire_json::put(&report, "error", input["error"]);
        wire_json::put(&report, "failed_at", time);
        wire_json::put(&report, "failure_log", path);
        wire_json::put(&report, "failure_reminder", {{"scheduled", false}});
        raw.assign(report.dump());
    }
    auto next = advance(before, event);
    if (!next)
        return failed();
    auto update = prepare(
        db.get(),
        "UPDATE dreaming_runs SET status=?,report_json=?,updated_at=? WHERE run_id=? AND status=? AND updated_at=?");
    if (step(update.get(), {*next, raw, time, *id, *phase, *stamp}) != SQLITE_DONE ||
        sqlite3_changes(db.get()) != 1 ||
        sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failed();
    if (action == Action::reject)
        return {Status::ok, Json::array({*id, raw}).dump()};
    return {Status::ok, std::string(*next)};
}
}
