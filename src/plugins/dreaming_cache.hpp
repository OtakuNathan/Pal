#pragma once
#include "../include/pal_native/interop/sqlite/config/options.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dreaming_plan.hpp"
#include "pal_native/sqlite_helpers.hpp"
namespace pal::native_v1::dreaming::cache {
using plan::Json;
inline Receipt failure() {
    return {Status::unavailable, "Dreaming review cache transaction failed"};
}
inline Receipt invalid() {
    return {Status::invalid, "invalid Dreaming review cache record"};
}
inline sqlite::Database open(std::string path, bool write) noexcept {
    if (!path.ends_with("/memory/archive.sqlite3") || path.find('\0') != std::string::npos)
        return {};
    sqlite3* raw = nullptr;
    int code = sqlite3_open_v2(
        path.c_str(), &raw,
        (write ? SQLITE_OPEN_READWRITE : SQLITE_OPEN_READONLY) | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database db(raw);
    if (code != SQLITE_OK || sqlite3_busy_timeout(raw, 250) != SQLITE_OK ||
        interop::distrust_schema(raw) != SQLITE_OK)
        return {};
    return db;
}
inline sqlite::Statement prepare(sqlite3* db, char const* sql) noexcept {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return {};
    return sqlite::Statement(stmt);
}
inline int step(sqlite3_stmt* stmt, std::initializer_list<std::string_view> fields) noexcept {
    if (!stmt || sqlite3_reset(stmt) != SQLITE_OK)
        return SQLITE_ERROR;
    int n = 1;
    for (auto field : fields)
        if (sqlite::bind_text(stmt, n++, field) != SQLITE_OK)
            return SQLITE_ERROR;
    return sqlite3_step(stmt);
}
inline bool reviewed(Json const* result, Json const* review) {
    auto merges = result->find("merges");
    return merges != result->end() && merges->is_array() &&
           (merges->empty() ||
            (review->contains("approved") && (*review)["approved"] == true &&
             review->contains("issues") && (*review)["issues"] == Json::array()));
}
inline Receipt lookup(sqlite3* db, std::string key) noexcept {
    auto statement =
        prepare(db, "SELECT result_json,review_json FROM dreaming_batches WHERE fingerprint=?");
    int code = step(statement.get(), {key});
    if (code == SQLITE_DONE)
        return {Status::ok, {}};
    if (code != SQLITE_ROW)
        return failure();
    auto record = sqlite::column_text(statement.get(), 0),
         proof = sqlite::column_text(statement.get(), 1);
    if (!record.value || !proof.value)
        return invalid();
    auto value = Json::parse(*record.value, nullptr, false),
         binding = Json::parse(*proof.value, nullptr, false);
    if (!value.is_object() || !binding.is_object())
        return invalid();
    auto hash = plan::sha256(value.dump());
    if (hash.empty())
        return plan::digest_failure();
    if (binding["input_fingerprint"] != key || binding["output_hash"] != hash ||
        !reviewed(&value, &binding["review"]))
        return {Status::ok, {}};
    return {Status::ok, std::exchange(*record.value, {})};
}
inline Receipt dispatch(Action action, Json input) noexcept {
    if (!plan::id(&input["path"]) || !plan::id(&input["key"]))
        return invalid();
    auto key = input["key"].get<std::string>();
    auto db = open(input["path"].get<std::string>(), action == Action::save);
    if (!db)
        return failure();
    if (action == Action::lookup) {
        auto result = lookup(db.get(), transfer::move(key));
        return {result.status, std::exchange(result.text, {})};
    }
    auto* result = &input["result"];
    auto* review = &input["review"];
    if (!result->is_object() || !review->is_object() || !reviewed(result, review) ||
        !plan::id(&input["scope"]) || !plan::id(&input["time"]) || !input["refs"].is_array() ||
        !input["members"].is_object() || input["members"].empty())
        return invalid();
    bool linked = !input["source"].is_null();
    if (linked && !plan::id(&input["source"]))
        return invalid();
    auto source = linked ? open(input["source"].get<std::string>(), false) : sqlite::Database{};
    if (linked && !source)
        return failure();
    auto deleted_source =
        linked ? prepare(source.get(), "SELECT 1 FROM deleted_memories WHERE document_id=?")
               : sqlite::Statement{};
    if (linked && !deleted_source)
        return failure();
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failure();
    auto deleted = prepare(db.get(), "SELECT 1 FROM deleted_memories WHERE document_id=?");
    if (!deleted)
        return failure();
    std::set<std::string> refs;
    for (auto ref_it = (input["refs"]).begin(); ref_it != (input["refs"]).end(); ++ref_it) {
        auto* ref = &*ref_it;
        if (!plan::id(ref))
            return invalid();
        auto id = ref->get<std::string>();
        refs.insert(id);
        for (auto stmt : {deleted.get(), deleted_source.get()}) {
            if (!stmt)
                continue;
            auto rc = step(stmt, {id});
            if (rc == SQLITE_ROW)
                return {Status::ok, "deleted"};
            if (rc != SQLITE_DONE)
                return failure();
        }
    }
    auto record = result->dump();
    auto hash = plan::sha256(record);
    if (hash.empty())
        return plan::digest_failure();
    Json binding = {{"input_fingerprint", key}, {"output_hash", hash}, {"review", *review}};
    auto batch = prepare(
        db.get(),
        "INSERT OR REPLACE INTO dreaming_batches(fingerprint,refs_json,result_json,review_json,created_at) VALUES(?,?,?,?,?)");
    if (step(batch.get(), {key, input["refs"].dump(), record, binding.dump(),
                           input["time"].get<std::string>()}) != SQLITE_DONE)
        return failure();
    if (!review->contains("oversized") || (*review)["oversized"] != true) {
        auto save = prepare(
            db.get(),
            "INSERT OR REPLACE INTO dreaming_pairs(left_ref,right_ref,scope,fingerprint) VALUES(?,?,?,?)");
        auto scope = input["scope"].get<std::string>();
        auto* members = &input["members"];
        for (auto a = members->begin(); a != members->end(); ++a) {
            if (!refs.contains(a.key()) || !a->is_string())
                return invalid();
            for (auto b = std::next(a); b != members->end(); ++b) {
                if (!b->is_string())
                    return invalid();
                auto fingerprint =
                    plan::sha256("[" + a->get<std::string>() + "," + b->get<std::string>() + "]");
                if (fingerprint.empty())
                    return plan::digest_failure();
                if (step(save.get(), {a.key(), b.key(), scope, fingerprint}) != SQLITE_DONE)
                    return failure();
            }
        }
    }
    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failure();
    return {Status::ok, "saved"};
}
}
