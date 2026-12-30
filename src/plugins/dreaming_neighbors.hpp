#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "dreaming_cache.hpp"
#include "sqlite_vectors.hpp"
#include "pal_native/utf8_validate.hpp"
namespace pal::native_v1::dreaming::neighbors {
using namespace cache;
using plan::Ids;
namespace vec = memory::vectors;
struct Document {
    Json identity, canonical, metadata;
    std::string semantic, key;
    uint64_t uses;
    Ids terms;
    std::optional<Ids> discovered;
};
using Documents = std::map<std::string, Document>;
using Frequencies = std::map<std::string, size_t, std::less<>>;
inline bool metadata(sqlite3* data, Documents* docs) noexcept {
    auto query = prepare(
        data,
        "SELECT e.* FROM memory_embeddings e JOIN memory_embedding_vec v USING(embedding_id) WHERE e.index_status='ready'");
    if (!query)
        return false;
    auto* row = query.get();
    int code;
    for (;;) {
        code = sqlite3_step(row);
        if (code != SQLITE_ROW)
            break;
        Json meta = Json::object();
        for (int i = 0; i < sqlite3_column_count(row); ++i) {
            auto column = sqlite::column_text(row, i);
            auto name = sqlite3_column_name(row, i);
            if (!column.valid || !name || !utf8::valid_utf8(name) ||
                (column.value && !utf8::valid_utf8(*column.value)))
                return false;
            wire_json::put(&meta, name, column.value ? Json(*column.value) : Json(nullptr));
        }
        if (!plan::id(&meta["document_id"]) || !plan::id(&meta["embedding_id"]))
            return false;
        auto doc = docs->find(meta["document_id"].get<std::string>());
        if (doc != docs->end())
            wire_json::replace(&doc->second.metadata, transfer::move(meta));
    }
    return code == SQLITE_DONE;
}
inline size_t length(std::string_view text) {
    return static_cast<std::size_t>(
        std::ranges::count_if(text, [](unsigned char c) { return (c & 192) != 128; }));
}
inline bool discover(sqlite3* data, std::string ref, Documents* docs, Frequencies const* freq,
                     int limit) noexcept {
    auto* doc = &docs->find(ref)->second;
    std::map<std::string, double, std::less<>> scores;
    auto collect = [ref = std::string_view(ref), doc, docs, scores = &scores](Ids hits) {
        size_t rank = 0;
        for (auto other = hits.cbegin(); other != hits.cend(); ++other) {
            ++rank;
            auto it = docs->find(*other);
            if (*other != ref && it != docs->end() && it->second.identity == doc->identity)
                (*scores)[*other] += 1.0 / static_cast<double>(rank);
        }
    };
    auto fetch = [data, limit, collect](char const* sql, std::string text) {
        auto statement = prepare(data, sql);
        auto* rows = statement.get();
        if (!rows || sqlite::bind_text(rows, 1, text) != SQLITE_OK ||
            sqlite3_bind_int(rows, 2, limit) != SQLITE_OK)
            return false;
        int code;
        Ids hits;
        std::set<std::string> seen;
        for (;;) {
            code = sqlite3_step(rows);
            if (code != SQLITE_ROW)
                break;
            auto key = sqlite::column_text(rows, 0);
            if (!key.value)
                return false;
            if (seen.insert(*key.value).second)
                hits.push_back(*key.value);
        }
        collect(transfer::move(hits));
        return code == SQLITE_DONE;
    };
    auto* terms = &doc->terms;
    std::ranges::sort(*terms, [freq](std::string_view a, std::string_view b) {
        auto left = freq->find(a)->second, right = freq->find(b)->second;
        if (left != right)
            return left < right;
        return length(a) != length(b) ? length(a) > length(b) : a < b;
    });
    std::string text;
    for (size_t i = 0; i < std::min<size_t>(24, terms->size()); ++i) {
        if (!text.empty())
            text += " OR ";
        text += '"';
        for (auto c : (*terms)[i]) {
            if (c == '"')
                text += '"';
            text += c;
        }
        text += '"';
    }
    if (!text.empty() &&
        !fetch(
            "SELECT document_id FROM memories_fts WHERE memories_fts MATCH ?1 ORDER BY bm25(memories_fts) LIMIT ?2",
            text))
        return false;
    if (!fetch(
            "SELECT document_id FROM memory_topics WHERE normalized_topic IN (SELECT normalized_topic FROM memory_topics WHERE document_id=?1 AND normalized_topic<>'') GROUP BY document_id ORDER BY count(*) DESC,document_id LIMIT ?2",
            ref))
        return false;
    auto* meta = &doc->metadata;
    if (!meta->is_null()) {
        vec::Json values;
        {
            auto query =
                prepare(data, "SELECT vector_blob FROM memory_embedding_vec WHERE embedding_id=?");
            if (step(query.get(), {(*meta)["embedding_id"].get<std::string>()}) != SQLITE_ROW)
                return false;
            auto* blob = static_cast<unsigned char const*>(sqlite3_column_blob(query.get(), 0));
            auto n = sqlite3_column_bytes(query.get(), 0);
            if (!blob || n <= 0)
                return false;
            wire_json::replace(&values, vec::Json::parse(blob, blob + n, nullptr, false));
        }
        if (!values.is_array() || !plan::id(&(*meta)["provider_id"]) ||
            !plan::id(&(*meta)["model_name"]) || !plan::id(&(*meta)["text_processing_version"]) ||
            !((*meta)["model_revision"].is_null() || (*meta)["model_revision"].is_string()))
            return false;
        vec::Identity space{(*meta)["provider_id"].get<std::string>(),
                            (*meta)["model_name"].get<std::string>(),
                            {},
                            (*meta)["text_processing_version"].get<std::string>(),
                            {}};
        if (!(*meta)["model_revision"].is_null())
            space.revision.emplace((*meta)["model_revision"].get<std::string>());
        auto matches = vec::nearest(data, transfer::move(space), transfer::move(values), limit + 1);
        if (!matches)
            return false;
        Ids ids;
        for (auto item = (*matches).cbegin(); item != (*matches).cend(); ++item)
            ids.push_back(item->first);
        std::ranges::sort(ids, [matches = &*matches](std::string_view a, std::string_view b) {
            auto x = matches->find(a)->second, y = matches->find(b)->second;
            return x != y ? x > y : a < b;
        });
        collect(transfer::move(ids));
    }
    if (!doc->canonical.is_null())
        for (auto item = docs->cbegin(); item != docs->cend(); ++item)
            if (item->first != ref && item->second.identity == doc->identity &&
                item->second.canonical == doc->canonical)
                scores[item->first] += 1;
    auto* fresh = &doc->discovered.emplace();
    fresh->reserve(scores.size());
    for (auto item = scores.cbegin(); item != scores.cend(); ++item)
        fresh->push_back(item->first);
    std::ranges::sort(*fresh, [scores = &scores](std::string_view a, std::string_view b) {
        auto x = scores->find(a)->second, y = scores->find(b)->second;
        return x != y ? x > y : a < b;
    });
    return true;
}
struct Cached {
    std::string key;
    Ids edges;
};
inline Receipt discover_all(Json input) noexcept {
    if (!plan::id(&input["path"]) || !plan::id(&input["generation"]) ||
        !plan::id(&input["scope"]) || !input["rows"].is_object() ||
        !input["neighbors"].is_number_unsigned())
        return invalid();
    auto limit = input["neighbors"].get<uint64_t>();
    auto path = input["path"].get<std::string>(),
         generation = input["generation"].get<std::string>();
    if (limit < 1 || limit >= INT_MAX || !memory::l3_inventory::detail::generation_name(generation))
        return invalid();
    auto catalog = open(path, true);
    if (!catalog)
        return failure();
    auto file = path.substr(0, path.rfind('/')) + "/generations/" + generation + "/memory.sqlite3";
    sqlite3* raw = nullptr;
    auto code =
        sqlite3_open_v2(file.c_str(), &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOFOLLOW, nullptr);
    sqlite::Database data(raw);
    if (code != SQLITE_OK || sqlite3_busy_timeout(raw, 250) != SQLITE_OK ||
        sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failure();
    Documents docs;
    Frequencies freq;
    for (auto [ref, row] : input["rows"].items()) {
        if (ref.empty() || !row.is_array() || row.size() != 5 || !row[0].is_array() ||
            row[0].size() != 3 || !row[2].is_number_unsigned() || !plan::id(&row[3]) ||
            !row[4].is_array())
            return invalid();
        Document doc{row[0], row[1], nullptr, row[3].get<std::string>(), {}, row[2].get<uint64_t>(),
                     {},     {}};
        std::set<std::string> seen;
        for (auto term = row[4].begin(); term != row[4].end(); ++term) {
            if (!plan::id(&*term))
                return invalid();
            auto word = term->get<std::string>();
            if (seen.insert(word).second)
                ++freq[word];
            doc.terms.push_back(transfer::move(word));
        }
        docs.emplace(ref, transfer::move(doc));
    }
    if (!metadata(raw, &docs))
        return failure();
    std::map<std::string, Cached> prior;
    std::set<std::string, std::less<>> removed, changed, affected;
    auto history = prepare(catalog.get(),
                           "SELECT document_id,fingerprint,neighbors_json FROM dreaming_neighbors");
    if (!history)
        return failure();
    for (;;) {
        code = sqlite3_step(history.get());
        if (code != SQLITE_ROW)
            break;
        auto ref = sqlite::column_text(history.get(), 0),
             key = sqlite::column_text(history.get(), 1),
             hits = sqlite::column_text(history.get(), 2);
        if (!ref.value || !key.value || !hits.value)
            return failure();
        auto list = Json::parse(*hits.value, nullptr, false);
        if (!list.is_array())
            return invalid();
        if (!docs.contains(*ref.value))
            removed.insert(*ref.value);
        Cached cached{*key.value, {}};
        for (auto value = list.begin(); value != list.end(); ++value) {
            if (!plan::id(&*value))
                return invalid();
            auto other = value->get<std::string>();
            if (!docs.contains(other))
                removed.insert(other);
            cached.edges.push_back(transfer::move(other));
        }
        prior.emplace(*ref.value, transfer::move(cached));
    }
    if (code != SQLITE_DONE)
        return failure();
    for (auto pos = docs.begin(); pos != docs.end(); ++pos) {
        auto const* ref = &pos->first;
        auto* doc = &pos->second;
        doc->key.assign(plan::sha256("{\"algorithm\":\"incremental_seed_v2\",\"document\":" +
                                     doc->semantic + ",\"index\":" + doc->metadata.dump() +
                                     ",\"neighbors\":" + std::to_string(limit) + "}"));
        if (doc->key.empty())
            return plan::digest_failure();
        auto old = prior.find(*ref);
        if (old != prior.end() && old->second.key == doc->key)
            continue;
        changed.insert(*ref);
        if (!discover(raw, *ref, &docs, &freq, int(limit)))
            return failure();
        affected.insert(doc->discovered->begin(), doc->discovered->end());
    }
    for (auto pos = docs.begin(); pos != docs.end(); ++pos) {
        auto const* ref = &pos->first;
        if (changed.contains(*ref))
            continue;
        auto* edges = &prior.find(*ref)->second.edges;
        if (affected.contains(*ref) ||
            std::ranges::any_of(*edges,
                                [changed = &changed, removed = &removed](std::string_view id) {
                                    return changed->contains(id) || removed->contains(id);
                                })) {
            if (!discover(raw, *ref, &docs, &freq, int(limit)))
                return failure();
        }
    }
    auto* db = catalog.get();
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failure();
    auto drop = prepare(db, "DELETE FROM dreaming_neighbors WHERE document_id=?");
    for (auto id = removed.cbegin(); id != removed.cend(); ++id)
        if (step(drop.get(), {*id}) != SQLITE_DONE)
            return failure();
    auto save = prepare(
        db,
        "INSERT OR REPLACE INTO dreaming_neighbors(document_id,fingerprint,neighbors_json) VALUES(?,?,?)");
    auto pairs = prepare(
        db, "SELECT fingerprint FROM dreaming_pairs WHERE left_ref=? AND right_ref=? AND scope=?");
    auto scope = input["scope"].get<std::string>();
    Json rows = Json::object();
    for (auto pos = docs.begin(); pos != docs.end(); ++pos) {
        auto const* ref = &pos->first;
        auto* doc = &pos->second;
        // Reuse unchanged adjacency in place. An empty refresh still supersedes the cache.
        auto const* links = doc->discovered ? &*doc->discovered : &prior.find(*ref)->second.edges;
        if (step(save.get(), {*ref, doc->key, Json(*links).dump()}) != SQLITE_DONE)
            return failure();
        Json edges = Json::array();
        for (auto other = links->cbegin(); other != links->cend(); ++other) {
            auto const* left = &(*ref < *other ? *ref : *other);
            auto const* right = &(*ref < *other ? *other : *ref);
            auto found = step(pairs.get(), {*left, *right, scope});
            bool checked = false;
            if (found == SQLITE_ROW) {
                auto stored = sqlite::column_text(pairs.get(), 0);
                if (!stored.value)
                    return failure();
                auto key = plan::sha256("[" + docs.find(*left)->second.semantic + "," +
                                        docs.find(*right)->second.semantic + "]");
                if (key.empty())
                    return plan::digest_failure();
                checked = *stored.value == key;
            } else if (found != SQLITE_DONE)
                return failure();
            edges.push_back(Json::array({*other, checked}));
        }
        wire_json::put(&rows, *ref,
                       Json::array({doc->identity[0], doc->uses, transfer::move(edges)}));
    }
    pairs.reset();
    auto result = plan::seed(Json{{"limit", input["limit"]}, {"rows", transfer::move(rows)}});
    if (result.status != Status::ok)
        return result;
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
        return failure();
    return result;
}
}
