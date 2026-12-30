#pragma once
#include "../include/pal_native/drain.hpp"
#include "../include/pal_native/json_write.hpp"
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "pal_native/interop/sqlite/transient.hpp"
#include "sqlite_documents.hpp"
#include "../history/search_terms.hpp"
#include <map>
#include <cmath>
#include <chrono>
#include <charconv>
namespace pal::native_v1::memory::ranking {
using Json = ir::Json;
using Scores = std::map<std::string, double, std::less<>>;
using Ordered = std::vector<std::pair<std::string, double>>;
inline Ordered order(Scores scores) noexcept {
    Ordered sorted(scores.begin(), scores.end());
    std::ranges::sort(
        sorted, [](std::pair<std::string_view, double> a, std::pair<std::string_view, double> b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
    return sorted;
}
inline Scores ranks(Scores scores) noexcept {
    Scores result;
    std::size_t rank = 0;
    for (auto item : transfer::Drain{order(transfer::move(scores))})
        result.emplace(std::exchange(item.first, {}), 1.0 / double(++rank));
    return result;
}
inline Scores normalize(Scores scores) noexcept {
    if (scores.empty())
        return {};
    auto [low, high] = std::ranges::minmax_element(scores, {}, &Scores::value_type::second);
    auto a = low->second, b = high->second;
    bool same = b - a <= 1e-9 * std::max(std::abs(a), std::abs(b));
    for (auto item = scores.begin(); item != scores.end(); ++item)
        item->second = same ? 1.0 : (item->second - a) / (b - a);
    return scores;
}
inline std::optional<double> timestamp(std::string_view value) noexcept {
    using namespace std::chrono;
    if (value.size() < 19 || value[4] != '-' || value[7] != '-' ||
        (value[10] != 'T' && value[10] != ' ') || value[13] != ':' || value[16] != ':')
        return {};
    auto digits = [value](std::size_t pos, std::size_t size) {
        unsigned n = 0;
        auto first = value.data() + pos;
        auto result = std::from_chars(first, first + size, n);
        return result.ec == std::errc{} && result.ptr == first + size ? int(n) : -1;
    };
    year_month_day date{year{digits(0, 4)}, month{unsigned(digits(5, 2))},
                        day{unsigned(digits(8, 2))}};
    int h = digits(11, 2), m = digits(14, 2), s = digits(17, 2);
    if (!date.ok() || int(date.year()) < 1 || h < 0 || m < 0 || s < 0 || h > 23 || m > 59 || s > 59)
        return {};
    auto time = sys_days{date} + hours{h} + minutes{m} + seconds{s};
    std::size_t pos = 19;
    double fraction = 0;
    if (pos < value.size() && (value[pos] == '.' || value[pos] == ',')) {
        auto start = ++pos;
        while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9')
            ++pos;
        if (start == pos)
            return {};
        auto width = std::min(pos - start, std::size_t{6});
        fraction = digits(start, width) / std::pow(10.0, double(width));
    }
    if (pos != value.size() && value.substr(pos) != "Z") {
        if (value.size() - pos != 6 || (value[pos] != '+' && value[pos] != '-') ||
            value[pos + 3] != ':')
            return {};
        auto oh = digits(pos + 1, 2), om = digits(pos + 4, 2);
        if (oh < 0 || oh > 23 || om < 0 || om > 59)
            return {};
        time -= minutes{(value[pos] == '+' ? 1 : -1) * (oh * 60 + om)};
    }
    return double(time.time_since_epoch().count()) + fraction;
}
struct Candidates {
    Scores lexical, topics, vectors;
    std::size_t fts = 0, like = 0;
};
inline std::optional<Scores> select(sqlite3* db, const char* sql, std::string_view query,
                                    int limit) noexcept {
    sqlite3_stmt* raw = nullptr;
    auto code = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    sqlite::Statement statement(raw);
    if (code != SQLITE_OK ||
        sqlite3_bind_text64(raw, 1, query.data(), query.size(), sqlite::copy_on_bind(),
                            SQLITE_UTF8) != SQLITE_OK ||
        sqlite3_bind_int(raw, 2, limit) != SQLITE_OK)
        return {};
    Scores scores;
    for (;;) {
        code = sqlite3_step(raw);
        if (code != SQLITE_ROW)
            break;
        auto id = l3_inventory::detail::text_column(raw, 0);
        auto value = sqlite3_column_double(raw, 1);
        if (!id || !std::isfinite(value))
            return {};
        scores[*id] = std::max(scores[*id], value);
    }
    if (code != SQLITE_DONE)
        return {};
    return scores;
}
inline std::optional<Candidates> candidates(sqlite3* data, std::string normalized, Json words,
                                            Json topics, int limit, Scores vectors) noexcept {
    Candidates result;
    result.vectors.merge(vectors);
    if (!normalized.empty()) {
        for (auto [query, weight] :
             transfer::Drain{search_terms::weighted(transfer::move(words))}) {
            auto scores = select(
                data,
                "SELECT document_id,-bm25(memories_fts) FROM memories_fts WHERE memories_fts MATCH ?1 ORDER BY bm25(memories_fts) LIMIT ?2",
                query, limit * 2);
            if (!scores)
                return {};
            for (auto item = scores->begin(); item != scores->end(); ++item)
                result.lexical[item->first] =
                    std::max(result.lexical[item->first], item->second * weight);
        }
        result.fts = result.lexical.size();
        auto chars =
            std::ranges::count_if(normalized, [](unsigned char c) { return (c & 0xc0) != 0x80; });
        if (chars < 3 || result.lexical.empty()) {
            constexpr auto sql = R"(SELECT document_id,
        3.0*(instr(lower(title),?1)>0)+2.0*(instr(lower(summary),?1)>0)+(instr(lower(search_text),?1)>0) AS score
        FROM memory_document_projection WHERE score>0 ORDER BY score DESC,document_id LIMIT ?2)";
            auto matches = select(data, sql, normalized, limit * 2);
            if (!matches)
                return {};
            result.like = matches->size();
            for (auto item = matches->begin(); item != matches->end(); ++item)
                result.lexical[item->first] = std::max(result.lexical[item->first], item->second);
        }
        if (result.lexical.size() > std::size_t(limit)) {
            auto sorted = order(std::exchange(result.lexical, {}));
            result.lexical.insert(sorted.begin(), sorted.begin() + limit);
        }
    }
    if (!topics.empty()) {
        auto matches = select(
            data,
            "SELECT document_id,count(*) AS score FROM memory_topics WHERE normalized_topic IN (SELECT value FROM json_each(?1)) GROUP BY document_id ORDER BY score DESC,document_id LIMIT ?2",
            topics.dump(), limit);
        if (!matches)
            return {};
        result.topics.merge(*matches);
    }
    return result;
}
inline std::optional<Json> score(sqlite3* data, sqlite3* catalog, std::string generation,
                                 recall::Query const* query, Candidates const* input) noexcept {
    std::set<std::string> ids;
    for (auto source : {&input->lexical, &input->topics, &input->vectors})
        for (auto item = (*source).cbegin(); item != (*source).cend(); ++item)
            ids.insert(item->first);
    std::map<std::string, Json> docs;
    Scores uses, times;
    for (auto id = ids.cbegin(); id != ids.cend(); ++id) {
        auto deleted = documents::one(
            catalog, "SELECT 'true' FROM deleted_memories WHERE document_id=?1", *id);
        if (!deleted)
            return {};
        if (!deleted->is_null())
            continue;
        auto doc = documents::document(data, *id, generation);
        if (!doc)
            return {};
        if (doc->is_null())
            continue;
        auto* count = &(*doc)["use_count"];
        if (!count->is_number_integer())
            return {};
        uses[*id] = std::log1p(std::max(count->get<double>(), 0.0));
        auto* used = &(*doc)["last_used_at"];
        auto* stamp = &(used->is_string() && !used->get_ptr<const std::string*>()->empty()
                            ? *used
                            : (*doc)["updated_at"]);
        if (stamp->is_string())
            if (auto t = timestamp(stamp->get_ref<std::string const&>()))
                times[*id] = *t;
        docs.emplace(*id, *transfer::move(doc));
    }
    auto usage = normalize(transfer::move(uses));
    auto recency = normalize(transfer::move(times));
    auto f = ranks(input->lexical), t = ranks(input->topics), v = ranks(input->vectors);
    auto nf = normalize(input->lexical), nt = normalize(input->topics),
         nv = normalize(input->vectors);
    Scores finals;
    for (auto pos = docs.begin(); pos != docs.end(); ++pos) {
        auto const* id = &pos->first;
        auto* doc = &pos->second;
        if ((query->kind && !query->kind->empty() && (*doc)["document_kind"] != *query->kind) ||
            (!query->scope.empty() && (*doc)["scope"] != query->scope) ||
            (!query->task_id.empty() && !(*doc)["task_id"].is_null() &&
             (*doc)["task_id"] != query->task_id))
            continue;
        double value =
            .35 * f[*id] + .15 * t[*id] + .40 * v[*id] + .05 * usage[*id] + .05 * recency[*id];
        finals[*id] = value;
        wire_json::put(doc, "scores",
                       {{"fts", nf[*id]},
                        {"topic", nt[*id]},
                        {"vector", nv[*id]},
                        {"fts_rank", f[*id]},
                        {"topic_rank", t[*id]},
                        {"vector_rank", v[*id]},
                        {"use_count", usage[*id]},
                        {"recency", recency[*id]},
                        {"source_count", double((f[*id] > 0) + (t[*id] > 0) + (v[*id] > 0))},
                        {"final", value}});
    }
    Json hits = Json::array();
    for (auto item : transfer::Drain{order(transfer::move(finals))}) {
        hits.push_back(std::exchange(docs[item.first], {}));
        if (hits.size() >= std::size_t(query->limit))
            break;
    }
    return Json{{"candidate_count", ids.size()}, {"hits", transfer::move(hits)}};
}
}
