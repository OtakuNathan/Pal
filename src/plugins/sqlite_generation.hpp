#pragma once
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "sqlite_space.hpp"
#include "../history/generation_data.hpp"
#include "revision_terms.hpp"
namespace pal::native_v1::memory::candidate_index {
using changes::Json;
using changes::Tokenizer;
using indexing::execute;
using documents::one;
using Selection = bootstrap::ReviewProviderSelection;
namespace db = l3_inventory::detail;
inline std::optional<std::string> archive(std::string payload, Tokenizer tokenize) noexcept {
    auto projection = revision_terms::prepare(transfer::move(payload));
    if (!projection)
        return {};
    return revision_terms::finish(*transfer::move(projection), transfer::move(tokenize));
}
inline bool reset(sqlite3* data, Selection input, vectors::Identity const* id) noexcept {
    auto tables = one(
        data,
        "SELECT json_group_array(name) FROM sqlite_master WHERE type='table' AND name GLOB 'memory_vec_idx_*' AND sql LIKE '%USING vec0%' AND ?1 IS NOT NULL",
        input.generation);
    if (!tables || !tables->is_array() || (!tables->empty() && !vectors::load(data)))
        return false;
    for (auto item = (*tables).begin(); item != (*tables).end(); ++item) {
        if (!item->is_string())
            return false;
        auto name = item->get<std::string>();
        if (!name.starts_with("memory_vec_idx_") ||
            name.find_first_not_of("0123456789abcdef_", 15) != name.npos ||
            !execute(data, "DROP TABLE " + name))
            return false;
    }
    auto config = changes::configuration(input.embedding, id);
    return !ir::validate_wire_json(&config) && execute(data, "DELETE FROM memory_embedding_vec") &&
           execute(data, "DELETE FROM memory_embeddings") &&
           execute(data, "INSERT OR REPLACE INTO memory_embedding_space VALUES(1,?1,NULL)",
                   {indexing::profile(id).dump()}) &&
           execute(data, "INSERT OR REPLACE INTO memory_embedding_configuration VALUES(1,?1)",
                   {config.dump()}) &&
           execute(data, "DELETE FROM memories_fts");
}
inline bool current(sqlite3* catalog, swap_facet::Source source, std::string candidate) noexcept {
    auto observed = db::committed_binding(catalog);
    auto* selected = std::get_if<l3_inventory::ProviderSnapshot>(&observed);
    if (!selected || selected->generation != source.generation ||
        selected->provider != source.provider)
        return false;
    auto hidden = one(
        catalog,
        "SELECT 'true' FROM generations WHERE generation_id=?1 AND collected=0 AND retired_at IS NULL AND published_at IS NULL",
        candidate);
    return hidden && hidden->is_boolean();
}
inline bool update(sqlite3* data, sqlite3* catalog, Selection input, vectors::Identity const* id,
                   std::optional<Json> replay, Tokenizer tokenize) noexcept {
    Json rows;
    if (replay) {
        auto profile =
            one(data, "SELECT profile_json FROM memory_embedding_space WHERE singleton=?1", "1");
        if (!profile || nlohmann::json(*profile) != nlohmann::json(indexing::profile(id)))
            return false;
        wire_json::replace(&rows, std::exchange(*replay, {}));
    } else {
        if (!reset(data, input, id))
            return false;
        auto selected = one(
            data,
            "SELECT json_group_array(document_id) FROM (SELECT document_id FROM memory_document_projection WHERE ?1 IS NOT NULL ORDER BY document_id)",
            input.generation);
        if (!selected)
            return false;
        wire_json::replace(&rows, *transfer::move(selected));
    }
    if (!rows.is_array())
        return false;
    for (auto item = rows.begin(); item != rows.end(); ++item) {
        if (!item->is_string() || *item == "")
            return false;
        auto ref = item->get<std::string>();
        auto deleted =
            one(catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", ref);
        if (!deleted)
            return false;
        if (replay) {
            if (!execute(data, "DELETE FROM memories_fts WHERE document_id=?1", {ref}) ||
                !execute(
                    data,
                    "DELETE FROM memory_embedding_vec WHERE embedding_id IN (SELECT embedding_id FROM memory_embeddings WHERE document_id=?1)",
                    {ref}) ||
                !execute(data, "DELETE FROM memory_embeddings WHERE document_id=?1", {ref}))
                return false;
        }
        if (!deleted->is_null())
            continue;
        auto row = documents::document(data, ref, input.generation);
        if (!row)
            return false;
        if (row->is_null())
            continue;
        if (!(*row)["title"].is_string() || !(*row)["search_text"].is_string() ||
            !changes::lexical(data, ref, &*row, tokenize) ||
            !changes::queue(data, ref, (*row)["search_text"].get<std::string>(), id))
            return false;
    }
    return replay || execute(data, "INSERT INTO memories_fts(memories_fts) VALUES ('optimize')");
}
inline bool prepare(Selection input, swap_facet::Source source, vectors::Identity const* id,
                    std::optional<Json> replay, Tokenizer tokenize) noexcept {
    data::detail::Files files;
    if (files.open(input.root, input.generation, false) || files.target_lock(false))
        return false;
    auto source_file = db::regular(files.directory.get(), "memory.sqlite3");
    if (!source_file.valid())
        return false;
    auto opened =
        db::open_read(input.root + "/memory/archive.sqlite3", l3_inventory::Stage::catalogue, 250);
    auto* catalog = std::get_if<sqlite::Database>(&opened);
    if (!catalog || !current(catalog->get(), source, input.generation))
        return false;
    auto storage = data::detail::open(files.path, false);
    auto* dbfile = std::get_if<sqlite::Database>(&storage);
    if (!dbfile || !execute(dbfile->get(), "BEGIN IMMEDIATE") ||
        !update(dbfile->get(), catalog->get(), input, id, transfer::move(replay),
                transfer::move(tokenize)))
        return false;
    if (!db::same_entry(files.directory.get(), "memory.sqlite3", source_file.get()) ||
        !db::same_entry(files.generations.get(), input.generation.c_str(), files.directory.get()) ||
        !db::same_entry(files.directory.get(), "writer.lock", files.writer.get()) ||
        db::close_read(std::get<sqlite::Database>(transfer::move(storage))) ||
        db::close_read(std::get<sqlite::Database>(transfer::move(opened))))
        return false;
    auto final =
        db::open_read(input.root + "/memory/archive.sqlite3", l3_inventory::Stage::catalogue, 250);
    auto* after = std::get_if<sqlite::Database>(&final);
    return after && current(after->get(), source, input.generation) &&
           !db::close_read(std::get<sqlite::Database>(transfer::move(final))) &&
           !source_file.close() && !files.close();
}
}
