#pragma once
#include "pal_native/json_tokens.hpp"
#include "pal_native/text_trim.hpp"
#include <map>
#include <set>
#include <thread>

namespace pal::native_v1::history::role_recall {
inline constexpr unsigned contract_version = 1;
enum class Code : unsigned { ok, wrong_thread, invalid, missing, invalid_version };
struct Entry {
    std::string identity, ref, kind, scope, source;
};
struct Batch {
    std::vector<Entry> entries;
};
struct Identities {
    std::vector<std::string> values;
};
struct RowsReceipt {
    Code code;
    std::vector<std::pair<std::string, std::string>> rows{};
};
struct SourcesReceipt {
    Code code;
    std::vector<std::string> sources{};
};
struct CountReceipt {
    Code code;
    std::size_t count{};
};
inline bool memory_ref(std::string_view value) noexcept {
    return value.starts_with("fact:") || value.starts_with("case:");
}
inline bool valid(std::string_view identity, std::string_view ref) noexcept {
    return !identity.empty() && identity.find('\0') == identity.npos && memory_ref(ref) &&
           ref.find('\0') == ref.npos;
}
inline bool eligible(Entry const& value) {
    return memory_ref(value.ref) && text::strip(value.kind) != "behavior_rule" &&
           text::strip(value.scope) != "behavior" && text::strip(value.source) != "behavior_advice";
}
// One role owns this small source ledger on its existing owner thread.
// No provider access, history/body scan, or workflow authority is here.
class Owner {
    const bool valid_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::map<std::string, std::string, std::less<>> rows_;
    Code admitted() const noexcept {
        return !valid_                                 ? Code::invalid_version
               : std::this_thread::get_id() != thread_ ? Code::wrong_thread
                                                       : Code::ok;
    }

  public:
    explicit Owner(unsigned version) noexcept : valid_(version == contract_version) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    Code record(Batch incoming) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        // Prepare/validate the entire eligible batch before touching live data.
        std::vector<std::pair<std::string, std::string>> pending;
        pending.reserve(incoming.entries.size());
        for (auto& entry : incoming.entries) {
            if (!eligible(entry))
                continue;
            if (!valid(entry.identity, entry.ref))
                return Code::invalid;
            pending.emplace_back(std::move(entry.identity), std::move(entry.ref));
        }
        for (auto& [identity, ref] : pending)
            rows_.insert_or_assign(std::move(identity), std::move(ref));
        return Code::ok;
    }
    Code assign(std::string identity, std::string ref) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (!valid(identity, ref))
            return Code::invalid;
        rows_.insert_or_assign(std::move(identity), std::move(ref));
        return Code::ok;
    }
    Code erase(std::string identity) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        return rows_.erase(identity) ? Code::ok : Code::missing;
    }
    Code remove(Identities removed) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        std::set<std::string, std::less<>> identities(
            std::make_move_iterator(removed.values.begin()),
            std::make_move_iterator(removed.values.end()));
        for (auto it = rows_.begin(); it != rows_.end();) {
            if (identities.contains(it->first) || identities.contains(it->second))
                it = rows_.erase(it);
            else
                ++it;
        }
        return Code::ok;
    }
    Code clear() noexcept {
        if (auto code = admitted(); code != Code::ok)
            return code;
        rows_.clear();
        return Code::ok;
    }
    Code restore(std::string raw) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        auto decoded = ir::split_json_object_strict(raw);
        auto* fields = std::get_if<ir::JsonObjectMembers>(&decoded);
        if (!fields)
            return Code::invalid;
        std::map<std::string, std::string, std::less<>> candidate;
        for (auto& field : *fields) {
            auto parsed = ir::parse_json(field.value);
            auto* value = std::get_if<ir::Json>(&parsed);
            if (!value || !value->is_string())
                return Code::invalid;
            auto ref = value->get<std::string>();
            if (!valid(field.key, ref))
                return Code::invalid;
            if (!candidate.emplace(std::move(field.key), std::move(ref)).second)
                return Code::invalid;
        }
        rows_ = std::move(candidate);
        return Code::ok;
    }
    CountReceipt count() const noexcept {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        return {Code::ok, rows_.size()};
    }
    RowsReceipt read() const {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        return {Code::ok, {rows_.begin(), rows_.end()}};
    }
    SourcesReceipt sources(Identities excluded) const {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        std::set<std::string, std::less<>> removed(std::make_move_iterator(excluded.values.begin()),
                                                   std::make_move_iterator(excluded.values.end())),
            refs;
        for (auto const& [identity, ref] : rows_)
            if (!removed.contains(ref))
                refs.insert(ref);
        return {Code::ok, {refs.begin(), refs.end()}};
    }
};
}
