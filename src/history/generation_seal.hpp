#pragma once
#include "../include/pal_native/transfer.hpp"
#include "generation_import.hpp"
#include "catalogue_metadata.hpp"

namespace pal::native_v1::memory::generation {
namespace detail {
struct SealTransaction {
    Receipt result;
    Candidate candidate;
    metadata::detail::Connection catalogue;
    Receipt finish(Stage stage, int system, int code) {
        result.stage = stage;
        result.system = system;
        result.sqlite = code;
        if (catalogue.db && !sqlite3_get_autocommit(catalogue.db.get())) {
            auto error = exec(catalogue.db.get(), "ROLLBACK");
            if (error != SQLITE_OK && !result.cleanup)
                result.cleanup = error;
        }
        if (auto error = close(&catalogue.db); error && !result.cleanup)
            result.cleanup = error;
        if (auto error = candidate.close(); error && !result.cleanup)
            result.cleanup = error;
        for (auto* fd : {&catalogue.directory, &catalogue.root})
            if (auto error = fd->close(); error && !result.cleanup)
                result.cleanup = error;
        if (result.cleanup && result.stage == Stage::complete)
            result.stage = Stage::cleanup;
        return std::exchange(result, {});
    }
    Receipt run(std::string root, std::string id) {
        result.generation.assign(id);
        if (root.empty() || root.find('\0') != root.npos || !catalogue::detail::identifier(id))
            return finish(Stage::input, EINVAL, 0);
        if (auto error = candidate.open(root, id))
            return finish(Stage::candidate, error, 0);
        if (auto error = candidate.lock())
            return finish(Stage::lock, error, 0);
        if (!catalogue.open(root, false))
            return finish(Stage::catalogue, catalogue.system, catalogue.code);
        auto raw = catalogue.db.get();
        auto code = exec(raw, "BEGIN");
        if (code != SQLITE_OK)
            return finish(Stage::catalogue, 0, code);
        auto head = catalogue::detail::observed_head(raw);
        if (auto* error = std::get_if<int>(&head))
            return finish(Stage::catalogue, 0, *error);
        auto current = std::get<std::optional<std::string>>(transfer::move(head));
        auto prepared = metadata::detail::statement(
            raw, "SELECT published_at,retired_at,collected FROM generations WHERE generation_id=?1",
            id);
        if (auto* error = std::get_if<int>(&prepared))
            return finish(Stage::catalogue, 0, *error);
        auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
        code = sqlite3_step(stmt.get());
        if (code == SQLITE_ROW) {
            auto published = sqlite::column_text(stmt.get(), 0),
                 retired = sqlite::column_text(stmt.get(), 1);
            if (!published.valid || !retired.valid || (retired.value && !retired.value->empty()) ||
                sqlite3_column_type(stmt.get(), 2) != SQLITE_INTEGER ||
                sqlite3_column_int64(stmt.get(), 2) != 0 || (published.value && current != id)) {
                stmt.reset();
                return finish(Stage::catalogue, 0, SQLITE_CONSTRAINT);
            }
            if (code = metadata::detail::done(stmt.get()); code != SQLITE_OK) {
                stmt.reset();
                return finish(Stage::catalogue, 0, code);
            }
        } else if (code != SQLITE_DONE || current || (id != "initial" && id != "migrated")) {
            stmt.reset();
            return finish(Stage::catalogue, 0, code == SQLITE_DONE ? SQLITE_NOTFOUND : code);
        }
        stmt.reset();
        auto sealed = seal_locked(&candidate, current != id);
        result.candidate = sealed.candidate;
        result.cleanup = sealed.cleanup;
        return finish(sealed.stage, sealed.system, sealed.sqlite);
    }
};
}
inline Receipt seal_generation(std::string root, std::string id) {
    return detail::SealTransaction{}.run(transfer::move(root), transfer::move(id));
}
}
