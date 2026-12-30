#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "generation_retention.hpp"
#include "memory_swap_store.hpp"
#include "review_state.hpp"

namespace pal::native_v1::memory::revision_archive {
using Json = nlohmann::json;
enum class Operation : unsigned {
    deleted_refs,
    is_deleted,
    inherit,
    forget,
    history,
    pending,
    unarchived,
    flush,
    search
};
enum class Stage {
    complete,
    input,
    open,
    begin,
    source,
    lease,
    read,
    stale,
    write,
    commit,
    cleanup
};
enum class Extent { not_applied, committed, unknown };
struct Receipt {
    Stage stage = Stage::complete;
    int system = 0, sqlite = 0, cleanup = 0;
    Extent extent = Extent::not_applied;
    std::vector<std::string> rows;
};
namespace detail {
using metadata::detail::statement;
using metadata::detail::done;
using catalogue::detail::exec;
using retention::detail::exists;
using Row = std::array<std::string, 5>; // identity, revision, document, successors, reason
using Rows = std::vector<Row>;
using Strings = std::set<std::string, std::less<>>;
inline std::optional<std::string> column(sqlite3_stmt* stmt, int at) {
    auto raw = sqlite::column_text(stmt, at);
    if (!raw.valid || !raw.value || !utf8::valid_utf8(*raw.value))
        return {};
    return std::exchange(*raw.value, {});
}
inline std::optional<Strings> string_set(Json value) {
    if (!value.is_array())
        return {};
    Strings result;
    for (auto item = value.begin(); item != value.end(); ++item) {
        if (!item->is_string())
            return {};
        result.insert(item->get<std::string>());
    }
    return result;
}
inline std::variant<Strings, int> tombstones(sqlite3* db) {
    auto prepared = statement(db, "SELECT document_id FROM deleted_memories");
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    Strings result;
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto id = column(stmt.get(), 0);
        if (!id)
            return SQLITE_CORRUPT;
        result.insert(*transfer::move(id));
    }
    if (code != SQLITE_DONE)
        return code;
    return result;
}
inline std::variant<Rows, int> read_rows(sqlite3* db, char const* sql,
                                         std::optional<std::string> query, std::int64_t limit) {
    auto prepared = statement(db, sql, transfer::move(query));
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    if (sqlite3_bind_parameter_count(stmt.get()) == 2) {
        auto code = sqlite3_bind_int64(stmt.get(), 2, limit);
        if (code != SQLITE_OK)
            return code;
    }
    Rows rows;
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        Row row;
        if (sqlite3_column_type(stmt.get(), 1) != SQLITE_INTEGER)
            return SQLITE_CORRUPT;
        row[1].assign(std::to_string(sqlite3_column_int64(stmt.get(), 1)));
        for (auto index : {0, 2, 3, 4}) {
            auto text = column(stmt.get(), index);
            if (!text)
                return SQLITE_CORRUPT;
            row[static_cast<std::size_t>(index)].assign(*transfer::move(text));
        }
        rows.push_back(transfer::move(row));
    }
    if (code != SQLITE_DONE)
        return code;
    return rows;
}
inline std::variant<Rows, int> pending(sqlite3* db, bool only_new) {
    if (!db)
        return Rows{};
    return read_rows(
        db,
        only_new
            ? "SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions WHERE archived=0"
            : "SELECT document_id,revision,document_json,successors_json,reason FROM memory_revisions",
        {}, 0);
}
inline std::variant<Rows, int> archived(sqlite3* db) {
    return read_rows(
        db,
        "SELECT document_id,content_revision,document_json,successors_json,reason FROM archive_records",
        {}, 0);
}
inline Json encode_row(Row const* row) {
    auto revision = Json::parse((*row)[1], nullptr, false);
    return Json::array({(*row)[0], transfer::move(revision), (*row)[2], (*row)[3], (*row)[4]});
}
inline std::optional<Strings> family(Row const* row) {
    auto successors = string_set(Json::parse((*row)[3], nullptr, false));
    if (!successors)
        return {};
    successors->insert((*row)[0]);
    return successors;
}
inline bool intersects(Strings const* a, Strings const* b) {
    for (auto item = (*a).cbegin(); item != (*a).cend(); ++item)
        if (b->contains(*item))
            return true;
    return false;
}
inline std::variant<Strings, int> closure(std::string ref, Rows const* pending_rows,
                                          Rows const* archive_rows) {
    std::map<std::string, Strings, std::less<>> links;
    for (auto const* rows : {pending_rows, archive_rows})
        for (auto row = (*rows).cbegin(); row != (*rows).cend(); ++row) {
            auto members = family(&*row);
            if (!members)
                return SQLITE_CORRUPT;
            // Star edges through the original are sufficient for a family.
            for (auto item = (*members).cbegin(); item != (*members).cend(); ++item) {
                links[(*row)[0]].insert(*item);
                links[*item].insert((*row)[0]);
            }
        }
    Strings refs;
    std::vector<std::string> queue{transfer::move(ref)};
    for (std::size_t at = 0; at < queue.size(); ++at) {
        if (!refs.insert(queue[at]).second)
            continue;
        auto found = links.find(queue[at]);
        if (found == links.end())
            continue;
        for (auto related = found->second.cbegin(); related != found->second.cend(); ++related)
            if (!refs.contains(*related))
                queue.push_back(*related);
    }
    return refs;
}
inline int remove_exact(sqlite3* db, char const* sql, char const* witness, std::string id,
                        bool fts) {
    auto prepared = statement(db, sql, id);
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    auto before = sqlite3_total_changes(db);
    auto code = done(stmt.get());
    if (code != SQLITE_OK)
        return code;
    if (!fts && sqlite3_total_changes(db) - before != sqlite3_changes(db))
        return SQLITE_CORRUPT;
    stmt.reset();
    auto remaining = exists(db, witness, transfer::move(id));
    if (auto* error = std::get_if<int>(&remaining))
        return *error;
    return std::get<bool>(remaining) ? SQLITE_CONSTRAINT : SQLITE_OK;
}
inline int add_tombstone(sqlite3* db, std::string id, std::string stamp) {
    auto code = retention::detail::write(db, "INSERT OR IGNORE INTO deleted_memories VALUES(?1,?2)",
                                         {id, stamp}, true);
    if (code != SQLITE_OK)
        return code;
    auto actual =
        exists(db, "SELECT 1 FROM deleted_memories WHERE document_id=?1", transfer::move(id));
    if (auto* error = std::get_if<int>(&actual))
        return *error;
    return std::get<bool>(actual) ? SQLITE_OK : SQLITE_CORRUPT;
}
using Pairs = std::vector<std::pair<std::string, std::string>>;
inline std::variant<Pairs, int> pairs(sqlite3* db, char const* sql) {
    auto prepared = statement(db, sql);
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    Pairs rows;
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto first = column(stmt.get(), 0), second = column(stmt.get(), 1);
        if (!first || !second)
            return SQLITE_CORRUPT;
        rows.emplace_back(*transfer::move(first), *transfer::move(second));
    }
    if (code != SQLITE_DONE)
        return code;
    return rows;
}
inline int forget(sqlite3* db, Strings const* refs, std::string stamp) {
    int code;
    for (auto ref = (*refs).cbegin(); ref != (*refs).cend(); ++ref) {
        if (code = add_tombstone(db, *ref, stamp); code != SQLITE_OK)
            return code;
        for (auto [sql, witness] :
             {std::pair{"DELETE FROM archive_records WHERE document_id=?1",
                        "SELECT 1 FROM archive_records WHERE document_id=?1 LIMIT 1"},
              std::pair{"DELETE FROM dreaming_neighbors WHERE document_id=?1",
                        "SELECT 1 FROM dreaming_neighbors WHERE document_id=?1 LIMIT 1"},
              std::pair{"DELETE FROM dreaming_pairs WHERE left_ref=?1 OR right_ref=?1",
                        "SELECT 1 FROM dreaming_pairs WHERE left_ref=?1 OR right_ref=?1 LIMIT 1"}})
            if (code = remove_exact(db, sql, witness, *ref, false); code != SQLITE_OK)
                return code;
        if (code =
                remove_exact(db, "DELETE FROM archive_fts WHERE document_id=?1",
                             "SELECT 1 FROM archive_fts WHERE document_id=?1 LIMIT 1", *ref, true);
            code != SQLITE_OK)
            return code;
    }
    auto batches = pairs(db, "SELECT fingerprint,refs_json FROM dreaming_batches");
    if (auto* error = std::get_if<int>(&batches))
        return *error;
    for (auto [fingerprint, raw] : transfer::Drain{std::get<Pairs>(transfer::move(batches))}) {
        auto members = string_set(Json::parse(raw, nullptr, false));
        if (!members)
            return SQLITE_CORRUPT;
        if (intersects(refs, &*members)) {
            if (code = remove_exact(db, "DELETE FROM dreaming_batches WHERE fingerprint=?1",
                                    "SELECT 1 FROM dreaming_batches WHERE fingerprint=?1 LIMIT 1",
                                    fingerprint, false);
                code != SQLITE_OK)
                return code;
        }
    }
    auto reviews = exists(db, "SELECT 1 FROM sqlite_master WHERE name=?1", "memory_reviews");
    if (auto* error = std::get_if<int>(&reviews))
        return *error;
    if (std::get<bool>(reviews)) {
        auto rows = pairs(db, "SELECT batch_id,state_json FROM memory_reviews");
        if (auto* error = std::get_if<int>(&rows))
            return *error;
        for (auto pair : transfer::Drain{std::get<Pairs>(transfer::move(rows))}) {
            auto id = std::exchange(pair.first, {});
            auto raw = transfer::move(pair).second;
            auto split = ir::split_json_object_strict(raw);
            auto* members = std::get_if<ir::JsonObjectMembers>(&split);
            if (!members)
                return SQLITE_CORRUPT;
            auto source = std::ranges::find(*members, "source", &ir::JsonObjectMember::key);
            if (source == members->end())
                continue;
            auto value = review_state::source_record(source->value);
            if (!value)
                return SQLITE_CORRUPT;
            auto found = value->policy.find("memory_refs");
            if (found == value->policy.end())
                continue;
            auto related = string_set(*found);
            if (!related)
                return SQLITE_CORRUPT;
            if (!intersects(refs, &*related))
                continue;
            auto scrubbed = review_state::invalidate(transfer::move(raw));
            if (scrubbed.code != review_state::Code::ok)
                return SQLITE_CORRUPT;
            if (code = retention::detail::write(
                    db, "UPDATE memory_reviews SET state_json=?1 WHERE batch_id=?2",
                    {scrubbed.state, id});
                code != SQLITE_OK)
                return code;
        }
    }
    auto runs = pairs(db, "SELECT run_id,report_json FROM dreaming_runs");
    if (auto* error = std::get_if<int>(&runs))
        return *error;
    // Preserve retained values' exact JSON lexemes (including opaque numbers).
    for (auto [id, raw] : transfer::Drain{std::get<Pairs>(transfer::move(runs))}) {
        auto split = ir::split_json_object_strict(raw);
        auto* members = std::get_if<ir::JsonObjectMembers>(&split);
        if (!members)
            return SQLITE_CORRUPT;
        Json kept = Json::object();
        ir::JsonObjectMembers preserved;
        for (auto member :
             transfer::Drain{std::get<ir::JsonObjectMembers>(transfer::move(split))}) {
            if (member.key == "outcome" || member.key == "processed_groups" ||
                member.key == "merged_groups" || member.key == "input_records" ||
                member.key == "groups" || member.key == "endpoints" ||
                member.key == "config_fingerprint" || member.key == "usage" ||
                member.key == "generation_id") {
                wire_json::put(&kept, member.key, nullptr);
                preserved.push_back(transfer::move(member));
            }
        }
        wire_json::put(&kept, "details_removed_after_forgetting", true);
        auto report =
            review_state::with_raw_members(transfer::move(kept), transfer::move(preserved));
        if (code = retention::detail::write(
                db, "UPDATE dreaming_runs SET report_json=?1 WHERE run_id=?2", {report, id});
            code != SQLITE_OK)
            return code;
    }
    return SQLITE_OK;
}
inline void append(Receipt* result, Row row) {
    // The lexical/provider adapter still owns DTO presentation. No filtering
    // or durable state is delegated to it.
    result->rows.push_back(encode_row(&row).dump());
}
inline bool match_rows(Rows const* expected, Json const* supplied) {
    if (!supplied->is_array() || supplied->size() != expected->size())
        return false;
    for (std::size_t i = 0; i < expected->size(); ++i) {
        auto const* row = &(*supplied)[i];
        if (!row->is_array() || row->size() != 6)
            return false;
        auto exact = encode_row(&(*expected)[i]);
        for (std::size_t at = 0; at < 5; ++at)
            if ((*row)[at] != exact[at])
                return false;
    }
    return true;
}
}
inline Receipt run(std::string root, unsigned kind, std::string generation, std::string payload,
                   std::string stamp, std::optional<std::string> expected_provider) {
    using namespace detail;
    struct Transaction {
        Receipt result;
        metadata::detail::Connection catalogue;
        data::detail::Files files;
        sqlite::Database source;
        bool committing = false, mutating = false;
        Receipt finish(Stage stage, int system, int code) {
            result.stage = stage;
            result.system = system;
            result.sqlite = code;
            if (source) {
                if (!sqlite3_get_autocommit(source.get())) {
                    if (auto error = exec(source.get(), "ROLLBACK");
                        error != SQLITE_OK && !result.cleanup)
                        result.cleanup = error;
                }
                if (auto error = generation::detail::close(&source); error && !result.cleanup)
                    result.cleanup = error;
            }
            if (auto error = files.close(); error && !result.cleanup)
                result.cleanup = error;
            if (catalogue.db) {
                auto raw = catalogue.db.get();
                if (!sqlite3_get_autocommit(raw)) {
                    auto code = exec(raw, "ROLLBACK");
                    if (code != SQLITE_OK) {
                        if (mutating)
                            result.extent = Extent::unknown;
                        if (!result.cleanup)
                            result.cleanup = code;
                    }
                } else if (committing && stage != Stage::complete)
                    result.extent = Extent::unknown;
                if (auto error = generation::detail::close(&catalogue.db); error && !result.cleanup)
                    result.cleanup = error;
            }
            for (auto* descriptor : {&catalogue.directory, &catalogue.root})
                if (auto error = descriptor->close(); error && !result.cleanup)
                    result.cleanup = error;
            if (result.cleanup && result.stage == Stage::complete)
                result.stage = Stage::cleanup;
            if (result.stage != Stage::complete)
                result.rows.clear();
            return std::exchange(result, {});
        }
        Receipt finish(Stage stage, int system) {
            return finish(transfer::move(stage), system, 0);
        }

        Receipt transact(std::string root, unsigned kind, std::string generation,
                         std::string payload, std::string stamp,
                         std::optional<std::string> expected_provider) {
            if (kind > static_cast<unsigned>(Operation::search) || root.empty() ||
                !metadata::detail::text(root))
                return finish(Stage::input, EINVAL);
            auto op = static_cast<Operation>(kind);
            bool write =
                op == Operation::inherit || op == Operation::forget || op == Operation::flush;
            auto input = Json::parse(payload, nullptr, false);
            if (input.is_discarded() ||
                (write && (stamp.empty() || !metadata::detail::text(stamp))))
                return finish(Stage::input, EINVAL);
            if ((op == Operation::forget || op == Operation::pending ||
                 op == Operation::unarchived || op == Operation::flush) &&
                generation.empty())
                return finish(Stage::input, EINVAL);
            if (!generation.empty() && (!catalogue::detail::identifier(generation) ||
                                        !(op == Operation::forget || op == Operation::history ||
                                          op == Operation::search || op == Operation::pending ||
                                          op == Operation::unarchived || op == Operation::flush)))
                return finish(Stage::input, EINVAL);
            if (!catalogue.open(root, write))
                return finish(Stage::open, catalogue.system, catalogue.code);
            auto db = catalogue.db.get();
            auto code = retention::detail::begin(db, write);
            if (code != SQLITE_OK)
                return finish(Stage::begin, 0, code);
            // Resident reads and deletion must observe the selected publication
            // inside the same catalogue transaction as the tombstones.
            if (expected_provider) {
                if ((op != Operation::forget && op != Operation::pending &&
                     op != Operation::unarchived && op != Operation::flush &&
                     op != Operation::history && op != Operation::search) ||
                    generation.empty() || expected_provider->empty())
                    return finish(Stage::input, EINVAL);
                auto check = [db, generation, expected_provider]() -> int {
                    auto prepared = statement(
                        db,
                        "SELECT b.provider_id FROM memory_head h JOIN generation_bindings b ON h.generation_id=b.generation_id JOIN generations g ON g.generation_id=h.generation_id "
                        "WHERE h.singleton=1 AND h.generation_id=?1 AND g.published_at IS NOT NULL AND g.retired_at IS NULL AND g.collected=0",
                        generation);
                    if (auto* error = std::get_if<int>(&prepared))
                        return *error;
                    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
                    auto rc = sqlite3_step(stmt.get());
                    if (rc == SQLITE_DONE)
                        return SQLITE_CONSTRAINT;
                    if (rc != SQLITE_ROW)
                        return rc;
                    return column(stmt.get(), 0) == expected_provider ? SQLITE_OK
                                                                      : SQLITE_CONSTRAINT;
                };
                if (auto rc = check(); rc != SQLITE_OK)
                    return finish(rc == SQLITE_CONSTRAINT ? Stage::stale : Stage::read, 0, rc);
            }
            if (!generation.empty()) {
                if (code = data::detail::registered(db, generation, false); code != SQLITE_OK)
                    return finish(Stage::source, 0, code);
                if (auto error = files.open(transfer::move(root), generation, false))
                    return finish(Stage::source, error);
                if (auto error = files.source_lock())
                    return finish(Stage::lease, error);
                auto opened = data::detail::open(files.path, true);
                if (auto* error = std::get_if<int>(&opened))
                    return finish(Stage::source, 0, *error);
                {
                    auto owned = std::get<sqlite::Database>(transfer::move(opened));
                    source.reset(owned.release());
                }
                if (code = exec(source.get(), "BEGIN"); code != SQLITE_OK)
                    return finish(Stage::source, 0, code);
            }
            if (op == Operation::deleted_refs) {
                auto refs = tombstones(db);
                if (auto* error = std::get_if<int>(&refs))
                    return finish(Stage::read, 0, *error);
                auto ids = std::get<Strings>(transfer::move(refs));
                result.rows.assign(ids.begin(), ids.end());
            } else if (op == Operation::is_deleted) {
                if (!input.is_string())
                    return finish(Stage::input, EINVAL);
                auto found = exists(db, "SELECT 1 FROM deleted_memories WHERE document_id=?1",
                                    input.get<std::string>());
                if (auto* error = std::get_if<int>(&found))
                    return finish(Stage::read, 0, *error);
                if (std::get<bool>(found))
                    result.rows.push_back(input.get<std::string>());
            } else if (op == Operation::inherit) {
                auto refs = string_set(transfer::move(input));
                if (!refs)
                    return finish(Stage::input, EINVAL);
                mutating = true;
                for (auto ref = (*refs).cbegin(); ref != (*refs).cend(); ++ref)
                    if (code = add_tombstone(db, *ref, stamp); code != SQLITE_OK)
                        return finish(Stage::write, 0, code);
            } else {
                auto values =
                    pending(source.get(), op == Operation::unarchived || op == Operation::flush);
                if (auto* error = std::get_if<int>(&values))
                    return finish(Stage::read, 0, *error);
                auto rows = std::get<Rows>(transfer::move(values));
                if (op == Operation::pending || op == Operation::unarchived) {
                    for (auto row : transfer::move(rows))
                        append(&result, transfer::move(row));
                } else if (op == Operation::flush) {
                    if (!match_rows(&rows, &input))
                        return finish(Stage::stale, 0, SQLITE_CONSTRAINT);
                    mutating = true;
                    if (code = swap::detail::archive(db, transfer::move(input), stamp);
                        code != SQLITE_OK)
                        return finish(Stage::write, 0, code);
                } else if (op == Operation::forget) {
                    if (!input.is_string() || input.get<std::string>().empty())
                        return finish(Stage::input, EINVAL);
                    auto old = archived(db);
                    if (auto* error = std::get_if<int>(&old))
                        return finish(Stage::read, 0, *error);
                    auto refs = closure(input.get<std::string>(), &rows, &std::get<Rows>(old));
                    if (auto* error = std::get_if<int>(&refs))
                        return finish(Stage::read, 0, *error);
                    auto ids = std::get<Strings>(transfer::move(refs));
                    mutating = true;
                    if (code = forget(db, &ids, stamp); code != SQLITE_OK)
                        return finish(Stage::write, 0, code);
                    result.rows.assign(ids.begin(), ids.end());
                } else {
                    if (!input.is_object() || !input.contains("deleted"))
                        return finish(Stage::input, EINVAL);
                    auto external = string_set(input["deleted"]);
                    if (!external)
                        return finish(Stage::input, EINVAL);
                    auto local = tombstones(db);
                    if (auto* error = std::get_if<int>(&local))
                        return finish(Stage::read, 0, *error);
                    auto deleted = std::get<Strings>(transfer::move(local));
                    deleted.insert(external->begin(), external->end());
                    Strings seen;
                    if (op == Operation::history) {
                        if (!input.contains("ref") || !input["ref"].is_string())
                            return finish(Stage::input, EINVAL);
                        auto ref = input["ref"].get<std::string>();
                        if (!deleted.contains(ref)) {
                            auto old = archived(db);
                            if (auto* error = std::get_if<int>(&old))
                                return finish(Stage::read, 0, *error);
                            auto selected = std::get<Rows>(transfer::move(old));
                            selected.insert(selected.end(), std::make_move_iterator(rows.begin()),
                                            std::make_move_iterator(rows.end()));
                            for (auto row : transfer::Drain{transfer::move(selected)}) {
                                if (!seen.insert(row[0]).second || deleted.contains(row[0]))
                                    continue;
                                auto members = family(&row);
                                if (!members)
                                    return finish(Stage::read, 0, SQLITE_CORRUPT);
                                if (members->contains(ref))
                                    append(&result, transfer::move(row));
                            }
                        }
                    } else {
                        if (!input.contains("queries") || !input["queries"].is_array() ||
                            !input.contains("terms") || !input.contains("rows") ||
                            !input.contains("limit") || !input["limit"].is_number_integer())
                            return finish(Stage::input, EINVAL);
                        auto terms = string_set(input["terms"]);
                        if (!terms || !match_rows(&rows, &input["rows"]))
                            return finish(Stage::stale, 0, SQLITE_CONSTRAINT);
                        if (input["limit"].is_number_unsigned() &&
                            input["limit"].get<std::uint64_t>() >
                                std::numeric_limits<std::int64_t>::max())
                            return finish(Stage::input, EINVAL);
                        auto limit = input["limit"].get<std::int64_t>();
                        for (auto query_it = (input["queries"]).begin();
                             query_it != (input["queries"]).end(); ++query_it) {
                            auto* query = &*query_it;
                            if (!query->is_string())
                                return finish(Stage::input, EINVAL);
                            auto hits = read_rows(
                                db,
                                "SELECT a.document_id,a.content_revision,a.document_json,a.successors_json,a.reason FROM archive_fts f JOIN archive_records a ON a.document_id=f.document_id WHERE archive_fts MATCH ?1 ORDER BY bm25(archive_fts) LIMIT ?2",
                                query->get<std::string>(), limit);
                            if (auto* error = std::get_if<int>(&hits))
                                return finish(Stage::read, 0, *error);
                            for (auto row : transfer::Drain{std::get<Rows>(transfer::move(hits))})
                                if (!deleted.contains(row[0]) && seen.insert(row[0]).second)
                                    append(&result, transfer::move(row));
                            if (limit <= 0 ||
                                result.rows.size() >= static_cast<std::uint64_t>(limit))
                                break;
                        }
                        for (std::size_t at = 0; at < rows.size(); ++at) {
                            auto* row = &rows[at];
                            if (deleted.contains((*row)[0]) || seen.contains((*row)[0]))
                                continue;
                            auto tokens = string_set(input["rows"][at][5]);
                            if (!tokens)
                                return finish(Stage::input, EINVAL);
                            if (intersects(&*terms, &*tokens) && seen.insert((*row)[0]).second)
                                append(&result, std::exchange(*row, {}));
                        }
                        // Preserve the original slice semantics, including zero and
                        // negative limits, rather than silently changing the public result.
                        if (limit >= 0) {
                            if (result.rows.size() > static_cast<std::uint64_t>(limit))
                                result.rows.resize(static_cast<std::size_t>(limit));
                        } else {
                            auto tail = static_cast<std::uint64_t>(-(limit + 1)) + 1;
                            result.rows.resize(tail >= result.rows.size()
                                                   ? 0
                                                   : result.rows.size() -
                                                         static_cast<std::size_t>(tail));
                        }
                    }
                }
            }
            if (write) {
                committing = true;
                if (code = exec(db, "COMMIT"); code != SQLITE_OK)
                    return finish(Stage::commit, 0, code);
                result.extent = Extent::committed;
                committing = false;
            }
            return finish(Stage::complete, 0, 0);
        }
    };
    return Transaction{}.transact(transfer::move(root), kind, transfer::move(generation),
                                  transfer::move(payload), transfer::move(stamp),
                                  transfer::move(expected_provider));
}
inline Receipt run(std::string root, unsigned kind, std::string generation, std::string payload,
                   std::string stamp) {
    return run(transfer::move(root), kind, transfer::move(generation), transfer::move(payload),
               transfer::move(stamp), {});
}

}
