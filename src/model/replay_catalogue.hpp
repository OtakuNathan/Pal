#pragma once
#include "../include/pal_native/transfer.hpp"
#include <compare>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pal::native_v1::model::replay_catalogue {
inline constexpr unsigned contract_version = 1;
enum class Code { ok, invalid };
struct Row {
    std::string endpoint, model, shape, origin, assembly, url, auth, credential, access, family;
    std::optional<std::string> replay_contract;
    std::vector<std::pair<std::string, std::string>> aliases{};
};
struct Input {
    bool valid = true;
    std::vector<Row> rows;
};
struct Binding {
    std::string shape, endpoint, model;
    friend auto operator<=>(Binding, Binding) = default;
};
struct Selection {
    std::string endpoint;
    std::vector<Binding> bindings{};
    std::set<std::string, std::less<>> aliases{};
};
struct Receipt {
    Code code = Code::ok;
    std::vector<Selection> selections{};
};
inline std::string_view untail(std::string_view value) noexcept {
    while (value.ends_with('/'))
        value.remove_suffix(1);
    return value;
}
inline bool compatible(Row const* source, Row const* target) noexcept {
    if (source->origin == target->origin && source->assembly == target->assembly)
        return true;
    // Only the selected images declare the replay family. The catalogue
    // checks the exact service/access/shape and declared replay contract.
    return !source->family.empty() && source->family == target->family &&
           source->shape == target->shape && untail(source->url) == untail(target->url) &&
           source->auth == target->auth && source->credential == target->credential &&
           source->access == target->access && source->replay_contract == target->replay_contract;
}
inline bool digest(std::string_view value) noexcept {
    if (value.size() != 64)
        return false;
    for (auto digit : value)
        if (!((digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f')))
            return false;
    return true;
}
inline Receipt compile(Input input) {
    if (!input.valid)
        return {Code::invalid};
    std::set<std::string, std::less<>> current;
    for (auto row = input.rows.cbegin(); row != input.rows.cend(); ++row) {
        if (row->endpoint.empty() || row->model.empty() || row->shape.empty() ||
            row->assembly.empty() || !digest(row->origin) || !current.insert(row->endpoint).second)
            return {Code::invalid};
        std::set<std::string, std::less<>> aliases;
        for (auto entry = row->aliases.cbegin(); entry != row->aliases.cend(); ++entry)
            if (entry->first.empty() || !digest(entry->second) ||
                !aliases.insert(entry->first).second)
                return {Code::invalid};
    }
    Receipt result;
    result.selections.reserve(input.rows.size());
    for (auto target = input.rows.cbegin(); target != input.rows.cend(); ++target) {
        Selection selected{target->endpoint};
        std::set<Binding> accepted;
        for (auto source = input.rows.cbegin(); source != input.rows.cend(); ++source) {
            if (!compatible(&*source, &*target))
                continue;
            Binding binding{source->shape, source->endpoint, source->model};
            if (accepted.insert(binding).second)
                selected.bindings.push_back(transfer::move(binding));
        }
        for (auto entry = target->aliases.cbegin(); entry != target->aliases.cend(); ++entry) {
            if (entry->second != target->origin || current.contains(entry->first))
                continue;
            Binding binding{target->shape, entry->first, target->model};
            if (accepted.insert(binding).second)
                selected.bindings.push_back(transfer::move(binding));
            selected.aliases.insert(entry->first);
        }
        result.selections.push_back(transfer::move(selected));
    }
    return result;
}
}
