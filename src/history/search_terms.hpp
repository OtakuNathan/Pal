#pragma once
#include "../include/pal_native/json_write.hpp"
#include "../include/pal_native/transfer.hpp"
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
    auto emit = [seen = &seen, terms = &terms, token = &token] {
        while (!token->empty() &&
               (token->back() == '.' || token->back() == '_' || token->back() == '-'))
            token->pop_back();
        if (!token->empty() && seen->insert(*token).second)
            terms->push_back(*token);
        token->clear();
    };
    for (char byte : text) {
        auto c = static_cast<unsigned char>(byte);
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
    for (auto value = texts.begin(); value != texts.end(); ++value) {
        auto local = ascii_terms(value->get_ref<std::string const&>());
        if (local)
            rows.push_back(*transfer::move(local));
        else {
            positions.push_back(rows.size());
            batch.push_back(std::exchange(*value, {}));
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
        for (auto word = reply[i].cbegin(); word != reply[i].cend(); ++word) {
            if (!word->is_string())
                return {};
            auto const* term = &word->get_ref<std::string const&>();
            if (term->empty() || term->find('"') != term->npos || term->find('\0') != term->npos)
                return {};
        }
        wire_json::replace(&rows[positions[i]], std::exchange(reply[i], {}));
    }
    return rows;
}
inline std::vector<std::pair<std::string, double>> weighted(Json words) {
    std::vector<std::pair<std::string, double>> queries;
    if (words.empty())
        return queries;
    std::set<std::string> seen;
    auto add = [seen = &seen, queries = &queries, words = &words](std::size_t start,
                                                                  std::size_t size, double weight) {
        std::string phrase = "\"";
        for (std::size_t i = 0; i < size; ++i) {
            if (i)
                phrase += ' ';
            phrase += (*words)[start + i].get_ref<std::string const&>();
        }
        phrase += '"';
        if (seen->insert(phrase).second)
            queries->emplace_back(transfer::move(phrase), weight);
    };
    add(0, words.size(), 3.0);
    if (words.size() == 1)
        return queries;
    for (std::size_t size : {4u, 3u, 2u})
        for (std::size_t i = 0; i + size <= words.size(); ++i)
            add(i, size, size == 4 ? 2.6 : size == 3 ? 2.2 : 1.8);
    std::string any;
    for (auto term = words.cbegin(); term != words.cend(); ++term) {
        if (!any.empty())
            any += " OR ";
        any += '"' + term->get<std::string>() + '"';
    }
    queries.emplace_back(transfer::move(any), 0.8);
    return queries;
}
}
