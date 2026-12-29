#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
#include "sqlite_search_text.hpp"
#include "../history/search_terms.hpp"
#include "../history/revision_text.hpp"
namespace pal::native_v1::memory::revision_terms {
using Json = search_terms::Json;
struct Projection {
    Json rows, texts;
    std::vector<std::size_t> positions;
};
inline std::optional<Projection> prepare(std::string payload) noexcept {
    auto raw = Json::parse(payload, nullptr, false);
    if (!raw.is_array())
        return {};
    Json rows = Json::array(), texts = Json::array();
    std::vector<std::size_t> positions;
    for (auto item = raw.begin(); item != raw.end(); ++item) {
        if (!item->is_string())
            return {};
        auto row = Json::parse(item->get_ref<std::string const&>(), nullptr, false);
        if (!row.is_array() || row.size() != 5 || !row[1].is_number_integer() ||
            !row[0].is_string() || !row[2].is_string() || !row[3].is_string() ||
            !row[4].is_string())
            return {};
        auto value = revision_text::lexical(row[2].get<std::string>());
        if (value) {
            positions.push_back(rows.size());
            texts.push_back(search_text::normalize(*value, false));
        }
        row.push_back(nullptr);
        rows.push_back(transfer::move(row));
    }
    return Projection{transfer::move(rows), transfer::move(texts), transfer::move(positions)};
}
inline std::optional<std::string>
finish(Projection projection, std::function<std::string(std::string)> tokenize) noexcept {
    auto positions = std::exchange(projection.positions, {});
    auto rows = std::exchange(projection.rows, {});
    auto reply = search_terms::terms(transfer::move(projection).texts, transfer::move(tokenize));
    if (!reply || reply->size() != positions.size())
        return {};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        std::string joined;
        for (auto word_it = ((*reply)[i]).begin(); word_it != ((*reply)[i]).end(); ++word_it) {
            auto* word = &*word_it;
            if (!joined.empty())
                joined += ' ';
            joined += word->get_ref<std::string const&>();
        }
        wire_json::replace(&rows[positions[i]][5], transfer::move(joined));
    }
    return rows.dump();
}
}
