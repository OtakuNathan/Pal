#pragma once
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
    for (auto& item : raw) {
        if (!item.is_string())
            return {};
        auto row = Json::parse(item.get_ref<std::string const&>(), nullptr, false);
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
        rows.push_back(std::move(row));
    }
    return Projection{std::move(rows), std::move(texts), std::move(positions)};
}
inline std::optional<std::string>
finish(Projection projection, std::function<std::string(std::string)> tokenize) noexcept {
    auto [rows, texts, positions] = std::move(projection);
    auto reply = search_terms::terms(std::move(texts), std::move(tokenize));
    if (!reply || reply->size() != positions.size())
        return {};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        std::string joined;
        for (auto& word : (*reply)[i]) {
            if (!joined.empty())
                joined += ' ';
            joined += word.get_ref<std::string const&>();
        }
        rows[positions[i]][5] = std::move(joined);
    }
    return rows.dump();
}
}
