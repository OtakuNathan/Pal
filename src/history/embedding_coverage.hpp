#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "l3_inventory.hpp"
#include "catalogue_metadata.hpp"
#include <array>
#include <cmath>

namespace pal::native_v1::memory::embedding_coverage {
namespace l3 = l3_inventory;
using Json = ir::Json;
struct Sample {
    std::string document{}, text{};
    std::uint64_t limit = 1;
};
// Called under the offline candidate read scope and again under its exact
// publication writer exclusion after the provider-owned retrieval effect.
inline std::variant<Sample, int> verify(sqlite3* db, metadata::Profile expected) {
    auto space = metadata::detail::statement(
        db, "SELECT dimension FROM memory_embedding_space WHERE singleton=1");
    if (auto* error = std::get_if<int>(&space))
        return *error;
    auto space_stmt = std::get<sqlite::Statement>(transfer::move(space));
    auto space_code = sqlite3_step(space_stmt.get());
    if (space_code != SQLITE_ROW)
        return space_code == SQLITE_DONE ? SQLITE_NOTFOUND : space_code;
    auto space_type = sqlite3_column_type(space_stmt.get(), 0);
    auto space_dimension = sqlite3_column_int64(space_stmt.get(), 0);
    if (space_type != SQLITE_NULL && (space_type != SQLITE_INTEGER || space_dimension <= 0))
        return SQLITE_CONSTRAINT;
    if (sqlite3_step(space_stmt.get()) != SQLITE_DONE)
        return SQLITE_CORRUPT;
    space_stmt.reset();
    std::string sql =
        "SELECT e.index_status,v.vector_blob,v.dimension,e.provider_id,e.model_name,e.model_revision,e.text_processing_version "
        "FROM memory_embeddings e LEFT JOIN memory_embedding_vec v USING(embedding_id) WHERE ";
    // Same active fact/case relation as the established inventory.
    sql += l3::detail::active_condition;
    auto prepared = metadata::detail::statement(db, sql.c_str());
    if (auto* error = std::get_if<int>(&prepared))
        return *error;
    auto stmt = std::get<sqlite::Statement>(transfer::move(prepared));
    std::optional<std::uint64_t> dimension;
    int code;
    for (;;) {
        code = sqlite3_step(stmt.get());
        if (code != SQLITE_ROW)
            break;
        auto status = sqlite::column_text(stmt.get(), 0);
        if (!status.valid || status.value != "ready" ||
            sqlite3_column_type(stmt.get(), 1) != SQLITE_BLOB ||
            sqlite3_column_type(stmt.get(), 2) != SQLITE_INTEGER)
            return SQLITE_CONSTRAINT;
        auto size = sqlite3_column_bytes(stmt.get(), 1);
        auto* blob = static_cast<char const*>(sqlite3_column_blob(stmt.get(), 1));
        auto declared = sqlite3_column_int64(stmt.get(), 2);
        if (size <= 0 || !blob || declared <= 0 || space_type != SQLITE_INTEGER ||
            declared != space_dimension)
            return SQLITE_CONSTRAINT;
        constexpr std::array<std::string_view, 4> keys{"provider_id", "model_name",
                                                       "model_revision", "text_processing_version"};
        for (std::size_t i = 0; i < keys.size(); ++i) {
            auto expected_value = expected.find(std::string(keys[i]));
            auto actual = sqlite::column_text(stmt.get(), static_cast<int>(i + 3));
            if (expected_value == expected.end() || !actual.valid ||
                actual.value != expected_value->second)
                return SQLITE_CONSTRAINT;
        }
        auto parsed = ir::parse_json(std::string_view(blob, static_cast<std::size_t>(size)));
        auto* vector = std::get_if<Json>(&parsed);
        if (!vector || !vector->is_array() ||
            vector->size() != static_cast<std::uint64_t>(declared))
            return SQLITE_CONSTRAINT;
        bool nonzero = false;
        for (auto item = (*vector).cbegin(); item != (*vector).cend(); ++item) {
            if (!item->is_number())
                return SQLITE_CONSTRAINT;
            auto number = item->get<double>();
            if (!std::isfinite(number))
                return SQLITE_CONSTRAINT;
            nonzero |= number != 0.0;
        }
        if (!nonzero || (dimension && *dimension != static_cast<std::uint64_t>(declared)))
            return SQLITE_CONSTRAINT;
        dimension.emplace(static_cast<std::uint64_t>(declared));
    }
    if (code != SQLITE_DONE)
        return code;
    stmt.reset();
    // A ready metadata scan alone cannot prove every active projection has
    // its canonical primary row. The provider facet must have filled them.
    auto missing = metadata::detail::statement(
        db,
        "SELECT 1 FROM memory_document_projection d LEFT JOIN memory_embeddings e ON e.embedding_id=d.document_id||':primary' AND e.document_id=d.document_id "
        "WHERE e.embedding_id IS NULL LIMIT 1");
    if (auto* error = std::get_if<int>(&missing))
        return *error;
    auto missing_statement = std::get<sqlite::Statement>(transfer::move(missing));
    code = sqlite3_step(missing_statement.get());
    if (code != SQLITE_DONE)
        return code == SQLITE_ROW ? SQLITE_CONSTRAINT : code;
    missing_statement.reset();
    auto sample = metadata::detail::statement(
        db,
        "SELECT document_id,search_text,(SELECT count(*) FROM memory_embeddings) FROM memory_document_projection LIMIT 1");
    if (auto* error = std::get_if<int>(&sample))
        return *error;
    auto sample_statement = std::get<sqlite::Statement>(transfer::move(sample));
    code = sqlite3_step(sample_statement.get());
    if (code == SQLITE_DONE)
        return Sample{};
    if (code != SQLITE_ROW)
        return code;
    auto document = sqlite::column_text(sample_statement.get(), 0),
         text = sqlite::column_text(sample_statement.get(), 1);
    auto limit = sqlite3_column_int64(sample_statement.get(), 2);
    if (!document.valid || !document.value || !text.valid || !text.value ||
        sqlite3_column_type(sample_statement.get(), 2) != SQLITE_INTEGER || limit < 0)
        return SQLITE_CORRUPT;
    if (code = sqlite3_step(sample_statement.get()); code != SQLITE_DONE)
        return code;
    return Sample{std::exchange(*document.value, {}), std::exchange(*text.value, {}),
                  static_cast<std::uint64_t>(std::max<std::int64_t>(1, limit))};
}
}
