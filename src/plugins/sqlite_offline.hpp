#pragma once
#include "sqlite_generation.hpp"
namespace pal::native_v1::memory::offline {
using namespace bootstrap;
using Selection = ReviewProviderSelection;
using namespace candidate_index;
template <class Work> bool workspace(Selection input, bool write, Work work) noexcept {
    if (input.provider != "sqlite_vec_l3" || !db::generation_name(input.generation))
        return false;
    data::detail::Files files;
    if (files.open(input.root, input.generation, false) ||
        (write ? files.target_lock(false) : files.source_lock()))
        return false;
    auto file = db::regular(files.directory.get(), "memory.sqlite3");
    auto catalog =
        db::open_read(input.root + "/memory/archive.sqlite3", l3_inventory::Stage::catalogue, 250);
    auto* archive = std::get_if<sqlite::Database>(&catalog);
    if (!file.valid() || !archive ||
        data::detail::registered(archive->get(), input.generation, true))
        return false;
    auto opened = data::detail::open(files.path, !write);
    auto* storage = std::get_if<sqlite::Database>(&opened);
    if (!storage || !execute(storage->get(), write ? "BEGIN IMMEDIATE" : "BEGIN") ||
        !work(storage->get(), archive->get()))
        return false;
    return db::same_entry(files.directory.get(), "memory.sqlite3", file.get()) &&
           db::same_entry(files.generations.get(), input.generation.c_str(),
                          files.directory.get()) &&
           (!write || db::same_entry(files.directory.get(), "writer.lock", files.writer.get())) &&
           !db::close_read(std::move(*storage)) && !db::close_read(std::move(*archive)) &&
           !file.close() && !files.close();
}
template <class Work> bool candidate(Selection input, bool write, Work work) noexcept {
    auto id = embedding_identity::from_configuration(vectors::configuration(input.embedding));
    return id && workspace(std::move(input), write,
                           [&](sqlite3* db, sqlite3* archive) { return work(db, archive, *id); });
}
inline std::optional<std::string> identity(Selection input) noexcept {
    auto id = embedding_identity::from_configuration(vectors::configuration(input.embedding));
    if (!id || input.provider != "sqlite_vec_l3")
        return {};
    if (!input.generation.empty() &&
        !candidate(input, false, [](sqlite3*, sqlite3*, auto const&) { return true; }))
        return {};
    return indexing::profile(*id).dump();
}
inline bool prepare(Selection input, bool rebuild, ArchiveTokenizer tokenize) noexcept {
    return candidate(input, true, [&](sqlite3* data, sqlite3* catalog, auto const& id) {
        std::optional<Json> replay;
        if (!rebuild) {
            replay =
                one(data, R"(SELECT json_group_array(document_id) FROM memory_document_projection d
       WHERE ?1 IS NOT NULL AND NOT EXISTS(SELECT 1 FROM memory_embeddings e WHERE e.embedding_id=d.document_id||':primary'))",
                    input.generation);
            if (!replay || !replay->is_array())
                return false;
        }
        return candidate_index::update(data, catalog, input, id, std::move(replay),
                                       std::move(tokenize));
    });
}
inline std::optional<RefreshBatch> queue(Selection input, std::uint32_t limit,
                                         bool retry) noexcept {
    if (!limit || limit > 10000)
        return {};
    RefreshBatch batch{{input.provider, limit, retry}, {}, 0};
    if (!candidate(input, false, [&](sqlite3* data, sqlite3* catalog, auto const& id) {
            auto space = vectors::local_space(data, id);
            if (!space || !space->available)
                return false;
            batch.dimension = space->dimension;
            return indexing::collect(data, catalog, batch);
        }))
        return {};
    return batch;
}
inline std::optional<RefreshBatch> collect(Selection input, std::uint32_t limit) noexcept {
    return queue(std::move(input), limit, true);
}
inline std::optional<RefreshBatch> pending(Selection input, std::uint32_t limit) noexcept {
    return queue(std::move(input), limit, false);
}
inline index_refresh::Receipt publish(Selection input, RefreshBatch batch, RefreshVectors vectors,
                                      std::string error) noexcept {
    std::optional<Json> report;
    if (!candidate(input, true, [&](sqlite3* data, sqlite3* catalog, auto const&) {
            report = indexing::publish(data, catalog, input, std::move(batch), std::move(vectors),
                                       std::move(error), true);
            return report.has_value();
        }))
        return {index_refresh::Code::unconfirmed,
                input.provider,
                {},
                "Embedding index publication unconfirmed"};
    return {index_refresh::Code::completed, input.provider, report->dump(), {}};
}
inline bool search(Selection input, std::string ref, std::uint64_t count,
                   RefreshVectors rows) noexcept {
    if (!count || count > std::numeric_limits<int>::max() || rows.size() != 1 || ref.empty())
        return false;
    return candidate(input, false, [&](sqlite3* data, sqlite3*, auto const& id) {
        auto space = vectors::local_space(data, id);
        if (!space || !space->available || space->dimension != rows.front().size())
            return false;
        auto scores =
            vectors::nearest(data, id, Json(std::move(rows.front())), static_cast<int>(count));
        return scores && scores->contains(ref);
    });
}
}
