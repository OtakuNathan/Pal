#pragma once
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
    return std::move(col.value);
}
inline Receipt apply(Action action, Json input) noexcept {
    if (!plan::id(input["path"]))
        return invalid_request();
    auto path = input["path"].get<std::string>();
    auto db = open(path, action != Action::scheduled);
    if (!db || sqlite3_exec(db.get(), action == Action::scheduled ? "BEGIN" : "BEGIN IMMEDIATE",
                            nullptr, nullptr, nullptr) != SQLITE_OK)
        return failed();
    auto head = prepare(
        db.get(),
        "SELECT generation_id FROM memory_head JOIN generation_bindings USING(generation_id) WHERE singleton=1 AND provider_id='sqlite_vec_l3'");
    auto rc = step(head.get(), {});
    if (rc == SQLITE_DONE)
        return {Status::unavailable, "Dreaming requires the committed sqlite_vec_l3 provider"};
    if (rc != SQLITE_ROW)
        return failed();
    auto source = text_at(head.get(), 0);
    if (!source)
        return failed();
    head.reset();
    auto target = input["attempt"];
    bool recover = action == Action::reject && target.is_null();
    if (!recover && (!target.is_object() || !plan::id(target["run_id"])))
        return invalid_request();
    auto query = prepare(
        db.get(),
        recover
            ? "SELECT run_id,status,source_generation,config_json,updated_at,report_json FROM dreaming_runs WHERE status NOT IN ('completed','failed') LIMIT 1"
            : "SELECT run_id,status,source_generation,config_json,updated_at,report_json FROM dreaming_runs WHERE run_id=?");
    rc = recover ? step(query.get(), {}) : step(query.get(), {target["run_id"].get<std::string>()});
    if (rc != SQLITE_DONE && rc != SQLITE_ROW)
        return failed();
    bool found = rc == SQLITE_ROW;
    auto column = [&](int slot) {
        return found ? text_at(query.get(), slot) : std::optional<std::string>{};
    };
    auto id = column(0), phase = column(1), generation = column(2), captured = column(3),
         stamp = column(4), prior = column(5);
    query.reset();
    if (found && (!id || !phase || !stamp || !prior))
        return failed();
    if (action == Action::scheduled) {
        if (!found || *phase != "scheduled" || generation != source || !captured)
            return {Status::unavailable, "Dreaming run no longer admitted"};
        return {Status::ok, Json::array({*id, *source, *captured, *stamp}).dump()};
    }
    if (!plan::id(input["time"]))
        return invalid_request();
    auto time = input["time"].get<std::string>();
    std::string raw;
    std::optional<std::string_view> next;
    if (action == Action::record) {
        if (!found || *phase != "scheduled" || generation != source || !captured ||
            target["source"] != *source || target["captured"] != *captured ||
            target["updated_at"] != *stamp)
            return stale();
        if (!plan::id(input["report"]))
            return invalid_request();
        raw = input["report"].get<std::string>();
        auto report = Json::parse(raw, nullptr, false);
        if (!report.is_object())
            return invalid_request();
        if (report["outcome"] == "merged") {
            if (report["review_attempt"] != *stamp)
                return stale();
            next = advance(State::Scheduled, Event::Reviewed);
        } else if (report["outcome"] == "no_changes") {
            next = advance(State::Scheduled, Event::NoChanges);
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
            if (!generation || target["source"] != *generation || !plan::id(target["updated_at"]))
                return {Status::ok, {}};
            bool handoff = input["publication"] == true;
            if (*phase == "publishing") {
                if (!handoff || report["review_attempt"] != target["updated_at"])
                    return {Status::ok, {}};
            } else if (*phase != "scheduled" || target["updated_at"] != *stamp ||
                       (!handoff && (!captured || target["captured"] != *captured)))
                return {Status::ok, {}};
        }
        next =
            advance(*phase == "publishing" ? State::Publishing : State::Scheduled, Event::Rejected);
        report["outcome"] = "failed";
        report["error"] = input["error"];
        report["failed_at"] = time;
        report["failure_log"] = path;
        report["failure_reminder"] = {{"scheduled", false}};
        raw = report.dump();
    }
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
