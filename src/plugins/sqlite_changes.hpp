#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sqlite_refresh.hpp"
#include "sqlite_search_text.hpp"
#include "../history/search_terms.hpp"
#include "../persistence/format.hpp"
#include "../persistence/legacy_display.hpp"
namespace pal::native_v1::memory::changes {
using Json = ir::Json;
using indexing::execute;
using documents::one;
using mutation::Reply;
using mutation::Evidence;
using Tokenizer = bootstrap::ArchiveTokenizer;
inline std::optional<std::string> hash(std::string_view value) noexcept {
    auto result = persistence::sha256_text(value);
    if (!result.failure.ok())
        return {};
    return persistence::hex(result.value);
}
inline std::optional<std::string> digest(Json value) noexcept {
    auto canonical = persistence::legacy_display::canonical_json(value.dump());
    if (!canonical)
        return {};
    return hash(*canonical);
}
constexpr auto star = std::array{"situation_text", "task_text", "action_text", "result_text"};
inline Json defaults(bool update) noexcept {
    Json dto = {{"mutation_id", nullptr}};
    for (auto key : {"title", "summary", "search_text", "situation_text", "task_text",
                     "action_text", "result_text"})
        wire_json::put(&dto, key, update ? Json(nullptr) : Json(""));
    wire_json::put(&dto, "topics", update ? Json(nullptr) : Json::array());
    if (update) {
        wire_json::put(&dto, "document_id", "");
        wire_json::put(&dto, "payload_patch", Json::object());
    } else {
        wire_json::put(&dto, "payload", Json::object());
        wire_json::put(&dto, "kind", "");
        wire_json::put(&dto, "scope", "system");
        for (auto key : {"task_id", "canonical_key", "dedupe_fingerprint"})
            wire_json::put(&dto, key, nullptr);
    }
    return dto;
}
inline std::optional<Json> request(Json input, bool update) noexcept {
    if (!input.is_object() || ir::validate_wire_json(&input))
        return {};
    auto dto = defaults(update);
    for (auto [name, value] : input.items()) {
        if (!dto.contains(name))
            return {};
        if (name == "topics") {
            if (!(update && value.is_null())) {
                if (!value.is_array())
                    return {};
                for (auto word = value.cbegin(); word != value.cend(); ++word)
                    if (!word->is_string())
                        return {};
            }
        } else if (dto[name].is_object()) {
            if (!value.is_object())
                return {};
        } else if (!value.is_string() && !(dto[name].is_null() && value.is_null()))
            return {};
        wire_json::put(&dto, name, std::exchange(value, {}));
    }
    if (update && dto["document_id"] == "")
        return {};
    return dto;
}
inline Json canonical(Json dto) noexcept {
    dto.erase("mutation_id");
    dto.erase("dedupe_fingerprint");
    auto* topics = &dto["topics"];
    std::set<std::string> unique;
    for (auto topic = topics->begin(); topic != topics->end(); ++topic)
        unique.insert(topic->get<std::string>());
    wire_json::replace(topics, unique);
    if (dto["search_text"] == "")
        wire_json::put(&dto, "search_text", dto["summary"] == "" ? dto["title"] : dto["summary"]);
    return dto;
}
inline std::optional<std::string> new_id(std::string kind) noexcept {
    std::array<unsigned char, 6> bytes{};
    if (RAND_bytes(bytes.data(), bytes.size()) != 1)
        return {};
    kind += "_";
    constexpr auto hex = "0123456789abcdef";
    for (auto value : bytes) {
        kind += hex[value >> 4];
        kind += hex[value & 15];
    }
    return kind;
}
inline bool topics(sqlite3* data, std::string ref, Json words) noexcept {
    std::set<std::string> seen;
    for (auto item = words.begin(); item != words.end(); ++item) {
        auto word = text::strip(item->get<std::string>());
        auto lower = search_text::lower(word);
        if (!lower)
            return false;
        auto key = search_text::normalize(*lower, true);
        if (key.empty() || !seen.insert(key).second)
            continue;
        if (!execute(
                data,
                "INSERT INTO memory_topics(topic_id,document_id,topic,normalized_topic,created_at) VALUES(?1,?2,?3,?4,strftime('%Y-%m-%dT%H:%M:%f+00:00','now'))",
                {ref + ":" + key, ref, word, key}))
            return false;
    }
    return true;
}
inline bool lexical(sqlite3* data, std::string ref, Json const* dto, Tokenizer tokenize) noexcept {
    Json fields = Json::array();
    for (auto key : {"title", "summary", "search_text"})
        fields.push_back(search_text::normalize(dto->at(key).get_ref<std::string const&>(), false));
    auto terms = search_terms::terms(transfer::move(fields), transfer::move(tokenize));
    if (!terms || terms->size() != 3)
        return false;
    std::array<std::string, 3> parts;
    for (unsigned i = 0; i < 3; ++i)
        for (auto term_it = ((*terms)[i]).begin(); term_it != ((*terms)[i]).end(); ++term_it) {
            auto* term = &*term_it;
            if (!parts[i].empty())
                parts[i] += ' ';
            parts[i] += term->get_ref<std::string const&>();
        }
    return execute(
        data, "INSERT INTO memories_fts(document_id,title,summary,search_text) VALUES(?1,?2,?3,?4)",
        {ref, parts[0], parts[1], parts[2]});
}
inline bool queue(sqlite3* data, std::string ref, std::string text,
                  vectors::Identity const* id) noexcept {
    auto fingerprint = hash(text);
    if (!fingerprint)
        return false;
    return execute(
        data,
        R"(INSERT INTO memory_embeddings(embedding_id,document_id,embedding_kind,provider_id,model_name,model_revision,text_processing_version,
 source_text_hash,embedding_norm,index_status,last_error,created_at,updated_at)
 VALUES(?1,?2,'primary',?3,?4,json_extract(?5,'$.model_revision'),?6,?7,NULL,'pending',NULL,
 strftime('%Y-%m-%dT%H:%M:%f+00:00','now'),strftime('%Y-%m-%dT%H:%M:%f+00:00','now')))",
        {ref + ":primary", ref, id->provider, id->model, indexing::profile(id).dump(),
         id->processing, *fingerprint});
}
inline std::optional<std::string> insert(sqlite3* data, Json dto, std::uint64_t revision,
                                         vectors::Identity const* id,
                                         Tokenizer tokenizer) noexcept {
    auto kind = dto["kind"].get<std::string>();
    auto record = new_id(kind);
    auto values = canonical(dto);
    auto fingerprint = digest(values);
    if (!record || !fingerprint || !revision)
        return {};
    auto ref = kind + ":" + *record;
    auto fact = kind == "fact";
    std::string sql =
        fact ? "INSERT INTO memory_facts(fact_id,"
             : "INSERT INTO memory_cases(case_id,situation_text,task_text,action_text,result_text,";
    sql +=
        R"(scope,task_id,title,summary,search_text,canonical_key,dedupe_fingerprint,payload_blob,lifecycle,content_revision,use_count,last_used_at,created_at,updated_at)
 SELECT ?2,)";
    if (!fact)
        sql +=
            R"(json_extract(?1,'$.situation_text'),json_extract(?1,'$.task_text'),json_extract(?1,'$.action_text'),json_extract(?1,'$.result_text'),)";
    sql +=
        R"(json_extract(?1,'$.scope'),json_extract(?1,'$.task_id'),json_extract(?1,'$.title'),json_extract(?1,'$.summary'),json_extract(?1,'$.search_text'),
 json_extract(?1,'$.canonical_key'),?3,json_extract(?1,'$.payload'),'active',?4,0,stamp,stamp,stamp FROM (SELECT strftime('%Y-%m-%dT%H:%M:%f+00:00','now') AS stamp))";
    if (!execute(data, transfer::move(sql),
                 {values.dump(), *record, *fingerprint, std::to_string(revision)}) ||
        !topics(data, ref, std::exchange(dto["topics"], {})) ||
        !lexical(data, ref, &values, transfer::move(tokenizer)) ||
        !queue(data, ref, values["search_text"].get<std::string>(), id))
        return {};
    return ref;
}
}
