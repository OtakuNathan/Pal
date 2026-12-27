#pragma once
#include <utility>
#include "../include/pal_native/transfer.hpp"
#include "dreaming_image.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <map>
#include <set>
#include <limits>

namespace pal::native_v1::dreaming::plan {
using Json = nlohmann::json;
using Ids = std::vector<std::string>;
inline Receipt bad() {
    return {Status::invalid, "invalid Dreaming neighborhood or tree"};
}
inline Receipt digest_failure() {
    return {Status::unavailable, "Dreaming identity digest unavailable"};
}
inline std::string sha256(std::string bytes) noexcept {
    unsigned char buf[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), buf, &length, EVP_sha256(), nullptr) != 1 ||
        length != 32)
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned i = 0; i < length; ++i) {
        out += hex[buf[i] >> 4];
        out += hex[buf[i] & 15];
    }
    return out;
}
inline std::string digest(Json value) noexcept {
    return sha256(value.dump()).substr(0, 16);
}
inline bool id(Json const* value) {
    return value->is_string() && !value->get_ptr<const std::string*>()->empty();
}
struct Seed {
    std::string kind;
    uint64_t uses;
    Ids neighbors;
};
struct Bucket {
    uint64_t weight;
    std::string name;
    Json value;
    auto order() const noexcept {
        return std::pair{std::numeric_limits<uint64_t>::max() - weight, std::string_view(name)};
    }
};
inline Receipt seed(Json input) noexcept {
    auto limit = input.find("limit"), rows = input.find("rows");
    if (limit == input.end() || !limit->is_number_unsigned() || limit->get<uint64_t>() < 2 ||
        rows == input.end() || !rows->is_object())
        return bad();
    std::map<std::string, Seed> seeds;
    std::vector<std::pair<bool, std::string>> order;
    for (auto [ref, row] : rows->items()) {
        if (ref.empty() || !row.is_array() || row.size() != 3 ||
            (row[0] != "case" && row[0] != "fact") || !row[1].is_number_unsigned() ||
            !row[2].is_array())
            return bad();
        Seed item{row[0].get<std::string>(), row[1].get<uint64_t>(), {}};
        Ids checked;
        std::set<std::string> seen;
        for (auto edge = row[2].begin(); edge != row[2].end(); ++edge) {
            if (!edge->is_array() || edge->size() != 2 || !id(&(*edge)[0]) ||
                !(*edge)[1].is_boolean())
                return bad();
            auto other = (*edge)[0].get<std::string>();
            if (ref == other || !rows->contains(other) || !seen.insert(other).second)
                return bad();
            ((*edge)[1].get<bool>() ? checked : item.neighbors).push_back(transfer::move(other));
        }
        order.emplace_back(item.neighbors.empty(), ref);
        item.neighbors.insert(item.neighbors.end(), checked.begin(), checked.end());
        seeds.emplace(ref, transfer::move(item));
    }
    std::ranges::sort(order);
    std::set<std::string> owned;
    std::vector<Bucket> groups;
    for (auto entry = order.cbegin(); entry != order.cend(); ++entry) {
        auto const* ref = &entry->second;
        if (!owned.insert(*ref).second)
            continue;
        auto const* root = &seeds.find(*ref)->second;
        Ids members{*ref}, references;
        auto weight = root->uses;
        for (auto other = root->neighbors.cbegin(); other != root->neighbors.cend(); ++other) {
            auto const* node = &seeds.find(*other)->second;
            if (node->kind != root->kind)
                return bad();
            if (members.size() < limit->get<uint64_t>() && owned.insert(*other).second) {
                if (node->uses > std::numeric_limits<uint64_t>::max() - weight)
                    return bad();
                weight += node->uses;
                members.push_back(*other);
            } else if (references.size() < 4)
                references.push_back(*other);
        }
        auto sorted = members;
        std::ranges::sort(sorted);
        auto hash = digest(sorted);
        if (hash.empty())
            return digest_failure();
        auto name = "cluster_" + hash;
        groups.push_back({weight, name, Json::array({name, root->kind, members, references})});
    }
    std::ranges::stable_sort(groups, {}, &Bucket::order);
    Json result = Json::array();
    for (auto group = groups.begin(); group != groups.end(); ++group)
        result.push_back(std::exchange(group->value, {}));
    return {Status::ok, result.dump()};
}
// The caller retains the original reference documents. Return only the bucket
// index and current primary IDs, including odd trailing nodes.
inline Receipt tree(Json input) noexcept {
    auto buckets = input.find("buckets"), replaced = input.find("successors");
    if (buckets == input.end() || !buckets->is_array() || replaced == input.end() ||
        !(replaced->is_object() || replaced->is_null()))
        return bad();
    for (auto [ref, next] : replaced->items())
        if (ref.empty() || !id(&next))
            return bad();
    auto result = Json::array();
    for (auto bucket = (*buckets).begin(); bucket != (*buckets).end(); ++bucket) {
        if (!bucket->is_array() || bucket->size() != 3 || !(*bucket)[0].is_number_unsigned() ||
            ((*bucket)[1] != "case" && (*bucket)[1] != "fact") || !(*bucket)[2].is_array())
            return bad();
        auto* children = &(*bucket)[2];
        if (children->empty())
            return bad();
        if (children->size() < 2 && !replaced->is_null())
            continue;
        auto nodes = Json::array();
        for (size_t i = 0; i < children->size(); i += 2) {
            std::set<std::string> seen;
            Ids members;
            for (size_t j = i; j < std::min(i + 2, children->size()); ++j) {
                if (!(*children)[j].is_array() || (*children)[j].empty())
                    return bad();
                for (auto key = (*children)[j].begin(); key != (*children)[j].end(); ++key) {
                    if (!id(&*key))
                        return bad();
                    auto ref = key->get<std::string>();
                    auto successor = replaced->find(ref);
                    if (successor != replaced->end())
                        ref.assign(successor->get<std::string>());
                    if (seen.insert(ref).second)
                        members.push_back(transfer::move(ref));
                }
            }
            auto hash = digest(Json::array({(*bucket)[1], members}));
            if (hash.empty())
                return digest_failure();
            nodes.push_back(Json::array({"tree_" + hash, members}));
        }
        result.push_back(Json::array({(*bucket)[0], nodes}));
    }
    return {Status::ok, result.dump()};
}
}
