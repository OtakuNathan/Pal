#pragma once
#include "pal_native/prompt_ir.hpp"
#include <functional>
#include <set>
namespace pal::native_v1::memory::search_terms {
using Json = ir::Json;
// Same lexical order as the provider's FTS writer. ASCII requires no dictionary.
inline std::optional<Json> ascii_terms(std::string_view text) {
    Json terms = Json::array();
    std::set<std::string> seen;
    std::string token;
    auto emit = [&] {
        while (!token.empty() &&
               (token.back() == '.' || token.back() == '_' || token.back() == '-'))
            token.pop_back();
        if (!token.empty() && seen.insert(token).second)
            terms.push_back(token);
        token.clear();
    };
    for (unsigned char c : text) {
        if (c >= 128)
            return {};
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            token += char(c);
        else if (c == '.' || c == '_' || c == '-') {
            if (!token.empty())
                token += char(c);
        } else
            emit();
    }
    emit();
    return terms;
}
inline std::optional<Json> terms(Json texts, std::function<std::string(std::string)> tokenize) {
    Json rows = Json::array(), batch = Json::array();
    std::vector<std::size_t> positions;
    for (auto& value : texts) {
        auto local = ascii_terms(value.get_ref<std::string const&>());
        if (local)
            rows.push_back(std::move(*local));
        else {
            positions.push_back(rows.size());
            batch.push_back(std::move(value));
            rows.push_back(nullptr);
        }
    }
    if (batch.empty())
        return rows;
    if (!tokenize)
        return {};
    auto reply = Json::parse(tokenize(batch.dump()), nullptr, false);
    if (!reply.is_array() || reply.size() != positions.size())
        return {};
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (!reply[i].is_array())
            return {};
        for (auto const& word : reply[i]) {
            if (!word.is_string())
                return {};
            auto const& term = word.get_ref<std::string const&>();
            if (term.empty() || term.find('"') != term.npos || term.find('\0') != term.npos)
                return {};
        }
        rows[positions[i]] = std::move(reply[i]);
    }
    return rows;
}
inline std::vector<std::pair<std::string, double>> weighted(Json words) {
    std::vector<std::pair<std::string, double>> queries;
    if (words.empty())
        return queries;
    std::set<std::string> seen;
    auto add = [&](std::size_t start, std::size_t size, double weight) {
        std::string phrase = "\"";
        for (std::size_t i = 0; i < size; ++i) {
            if (i)
                phrase += ' ';
            phrase += words[start + i].get_ref<std::string const&>();
        }
        phrase += '"';
        if (seen.insert(phrase).second)
            queries.emplace_back(std::move(phrase), weight);
    };
    add(0, words.size(), 3.0);
    if (words.size() == 1)
        return queries;
    for (std::size_t size : {4, 3, 2})
        for (std::size_t i = 0; i + size <= words.size(); ++i)
            add(i, size, size == 4 ? 2.6 : size == 3 ? 2.2 : 1.8);
    std::string any;
    for (auto const& term : words) {
        if (!any.empty())
            any += " OR ";
        any += '"' + term.get<std::string>() + '"';
    }
    queries.emplace_back(std::move(any), 0.8);
    return queries;
}
}
