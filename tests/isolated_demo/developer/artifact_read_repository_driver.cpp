#include "write_repository.hpp"
#include <cassert>
#include <cstdlib>
#include <unistd.h>

int main() {
    namespace ar = pal::native_v1::artifact::read_repository;
    char name[] = "/tmp/pal-artifact-read-fixture-XXXXXX";
    auto fd = mkstemp(name);
    assert(fd >= 0);
    assert(close(fd) == 0);
    sqlite3* raw = nullptr;
    assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    constexpr char schema[] =
        "CREATE TABLE artifact_records(artifact_id TEXT PRIMARY KEY,scope_key TEXT,turn_id TEXT,kind TEXT,source_channel TEXT,file_name TEXT,original_path TEXT,"
        "original_mime_type TEXT,original_size_bytes INTEGER,normalized_path TEXT,normalized_mime_type TEXT,normalized_size_bytes INTEGER,summary TEXT,status TEXT,"
        "notes TEXT,metadata_blob TEXT,created_at TEXT,updated_at TEXT);"
        "CREATE TABLE artifact_representations(representation_id TEXT PRIMARY KEY,artifact_id TEXT,representation_kind TEXT,selector_blob TEXT,path TEXT,"
        "mime_type TEXT,size_bytes INTEGER,text_preview TEXT,summary TEXT,status TEXT,metadata_blob TEXT,created_at TEXT,updated_at TEXT);"
        "CREATE TABLE artifact_hot_states(hot_id TEXT PRIMARY KEY,artifact_id TEXT,scope_key TEXT,last_accessed_at TEXT,expires_at TEXT,hard_expires_at TEXT,access_count INTEGER);"
        "INSERT INTO artifact_records VALUES('a','scope','turn','text','local','fixture','opaque','text/plain',4,'','',0,'summary','ready','','{}','1','2');"
        "INSERT INTO artifact_hot_states VALUES('h','a','scope','1','2','3',1);";
    assert(sqlite3_exec(raw, schema, nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_close(raw) == SQLITE_OK);
    const ar::Owner owner(1, name);
    assert(owner.status().code == ar::Code::ok);
    auto receipt = owner.query(static_cast<unsigned>(ar::Query::records), "scope", "turn");
    assert(receipt.code == ar::Code::ok && receipt.rows.size() == 1);
    assert(std::get<std::string>(receipt.rows.front().front()) == "a");
    assert(std::get<std::int64_t>(receipt.rows.front()[8]) == 4);
    auto counts = owner.query(static_cast<unsigned>(ar::Query::counts), "scope", "");
    assert(counts.code == ar::Code::ok && counts.rows.size() == 2);
    assert(std::get<std::int64_t>(counts.rows[0][1]) == 1);
    assert(std::get<std::int64_t>(counts.rows[1][1]) == 1);
    auto missing = owner.query(static_cast<unsigned>(ar::Query::missing_hot), "", "");
    assert(missing.code == ar::Code::ok && missing.rows.empty());
    assert(owner.query(100, "", "").code == ar::Code::invalid);
    const ar::WriteOwner write(2, name);
    assert(write.status().code == ar::Code::ok);
    auto row = receipt.rows.front();
    row[12] = std::string("new summary");
    row[16] = std::string("");
    row[17] = std::string("");
    auto saved = write.mutate(0, {row}, "3");
    assert(saved.code == ar::Code::ok && saved.extent == ar::Extent::committed && saved.count == 1);
    assert(std::get<std::string>(saved.rows[0][12]) == "new summary");
    assert(std::get<std::string>(saved.rows[0][16]) == "1");
    assert(std::get<std::string>(saved.rows[0][17]) == "3");
    row[15] = std::string("[]");
    auto invalid = write.mutate(0, {row}, "4");
    assert(invalid.code == ar::Code::invalid && invalid.extent == ar::Extent::not_applied);
    assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(
        sqlite3_exec(
            raw,
            "CREATE TRIGGER reject_record BEFORE INSERT ON artifact_records BEGIN SELECT RAISE(ABORT,'fixture refusal'); END",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_close(raw) == SQLITE_OK);
    row[15] = std::string("{}");
    auto failed = write.mutate(0, {row}, "4");
    assert(failed.code != ar::Code::ok && failed.extent == ar::Extent::rolled_back);
    assert(owner.query(0, "a", "").rows == saved.rows);
    auto deleted = write.mutate(5, {{std::string("a")}}, "");
    assert(deleted.code == ar::Code::ok && deleted.extent == ar::Extent::committed &&
           deleted.count == 1);
    assert(owner.query(6, "h", "").rows.empty());
    assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(
        sqlite3_exec(
            raw,
            "DROP TRIGGER reject_record;"
            "INSERT INTO artifact_hot_states VALUES('h','a','scope','1','2','3',1);"
            "INSERT INTO artifact_representations VALUES('rep','a','text','{}','opaque','text/plain',4,'','summary','ready','{}','1','2');",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_close(raw) == SQLITE_OK);
    auto retired =
        write.mutate(6, {{std::string("a"), std::string("expired"), std::string("5")}}, "5");
    assert(retired.code == ar::Code::ok && retired.count == 1 &&
           retired.extent == ar::Extent::committed);
    assert(std::get<std::string>(retired.rows[0][13]) == "retiring");
    assert(std::get<std::string>(retired.rows[0][6]).empty());
    auto error = retired.rows[0];
    error.emplace_back(std::string("fixture cleanup failed"));
    auto retained = write.mutate(7, {std::move(error)}, "6");
    assert(retained.code == ar::Code::ok && retained.extent == ar::Extent::committed);
    assert(owner.query(4, "rep", "").rows.size() == 1);
    assert(write.mutate(8, {retired.rows[0]}, "7").extent == ar::Extent::rolled_back);
    auto retry =
        write.mutate(6, {{std::string("a"), std::string("different"), std::string("7")}}, "7");
    assert(retry.code == ar::Code::ok && retry.count == 0);
    assert(std::get<std::string>(retry.rows[0][15]).find("expired") != std::string::npos);
    assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(
        sqlite3_exec(
            raw,
            "CREATE TRIGGER reject_completion BEFORE INSERT ON artifact_records BEGIN SELECT RAISE(ABORT,'fixture refusal'); END",
            nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_close(raw) == SQLITE_OK);
    auto failed_complete = write.mutate(8, {retry.rows[0]}, "8");
    assert(failed_complete.code != ar::Code::ok &&
           failed_complete.extent == ar::Extent::rolled_back);
    assert(owner.query(0, "a", "").rows == retry.rows &&
           owner.query(4, "rep", "").rows.size() == 1 && owner.query(6, "h", "").rows.size() == 1);
    assert(sqlite3_open_v2(name, &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    assert(sqlite3_exec(raw, "DROP TRIGGER reject_completion", nullptr, nullptr, nullptr) ==
           SQLITE_OK);
    assert(sqlite3_close(raw) == SQLITE_OK);
    auto complete = write.mutate(8, {retry.rows[0]}, "9");
    assert(complete.code == ar::Code::ok && complete.extent == ar::Extent::committed);
    assert(std::get<std::string>(complete.rows[0][13]) == "retired");
    assert(owner.query(4, "rep", "").rows.empty() && owner.query(6, "h", "").rows.empty());
    assert(write.mutate(8, {retry.rows[0]}, "10").code == ar::Code::invalid);

    assert(unlink(name) == 0);
    assert(owner.query(0, "a", "").code == ar::Code::storage);
}
