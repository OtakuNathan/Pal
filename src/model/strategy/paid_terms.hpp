#pragma once
#include "pal_native/model_cache_lifetime.hpp"
#include "pal_native/prompt_ir.hpp"
#include <cmath>
namespace pal::native_v1::model {
inline std::optional<std::vector<keepalive::Terms>>
declared_paid_terms(ir::Json const* cache) noexcept {
    std::vector<keepalive::Terms> result;
    auto prices = cache->find("paid_terms");
    if (prices == cache->end())
        return result;
    if (!prices->is_object())
        return {};
    for (auto it = prices->begin(); it != prices->end(); ++it) {
        auto ttl = it.key() == "5m"    ? 300u
                   : it.key() == "1h"  ? 3600u
                   : it.key() == "30m" ? 1800u
                                       : 0u;
        if (!ttl || !it->is_object() || it->size() != 5)
            return {};
        for (auto name : {"read", "write", "output", "price"}) {
            auto item = it->find(name);
            if (item == it->end() || !item->is_number() || !std::isfinite(item->get<double>()) ||
                item->get<double>() <= 0)
                return {};
        }
        auto limit = it->find("output_limit");
        if (limit == it->end() || !limit->is_number_unsigned())
            return {};
        result.push_back({it->at("read").get<double>(), it->at("write").get<double>(),
                          it->at("output").get<double>(), it->at("price").get<double>(), ttl,
                          limit->get<std::uint64_t>()});
    }
    return result;
}
}
