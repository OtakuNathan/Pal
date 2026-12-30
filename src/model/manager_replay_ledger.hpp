#pragma once
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#define SM_DEF "manager_replay_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::manager_replay {
inline constexpr unsigned contract_version = 1;
enum class Code : unsigned {
    ok,
    invalid,
    wrong_thread,
    duplicate_seed,
    capacity,
    missing_proof,
    duplicate_request,
    invalid_join,
    active
};
struct Strings {
    std::vector<std::string> values;
};
struct Seeded {
    Code code = Code::ok;
    bool value{};
};
struct Stats {
    Code code = Code::ok;
    std::size_t requests{}, active{}, proofs{};
};
using Phase = jacquard::ManagerReplayPhase;
using S = Phase::State;
using E = Phase::Event;
inline std::optional<S> transition(S from, E event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
class Owner final {
    using Set = std::set<std::string, std::less<>>;
    struct Scope {
        Set proofs;
        bool seeded{};
    };
    struct Request {
        std::string scope;
        S state;
    };
    bool valid_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::size_t limit_, active_{}, proofs_{};
    std::map<std::string, Scope, std::less<>> scopes_;
    std::map<std::string, Request, std::less<>> requests_;

    Code admitted() const noexcept {
        if (!valid_)
            return Code::invalid;
        return std::this_thread::get_id() == thread_ ? Code::ok : Code::wrong_thread;
    }
    static bool valid_strings(Strings const& values) noexcept {
        for (auto const& value : values.values)
            if (value.empty())
                return false;
        return true;
    }

  public:
    explicit Owner(unsigned version, unsigned limit)
        : valid_(version == contract_version && limit > 0), limit_(limit) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;

    Stats stats() const noexcept {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        return {Code::ok, requests_.size(), active_, proofs_};
    }
    Seeded seeded(std::string scope) const {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        auto found = scopes_.find(scope);
        return {Code::ok, found != scopes_.end() && found->second.seeded};
    }
    Code seed(std::string scope, Strings values) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (scope.empty() || !valid_strings(values))
            return Code::invalid;
        auto found = scopes_.find(scope);
        if (found != scopes_.end() && found->second.seeded)
            return Code::duplicate_seed;
        Set candidate;
        for (auto& proof : values.values)
            if (found == scopes_.end() || !found->second.proofs.contains(proof))
                candidate.insert(std::move(proof));
        if (candidate.size() > limit_ - proofs_)
            return Code::capacity;
        const auto added = candidate.size();
        auto& record = scopes_.try_emplace(std::move(scope)).first->second;
        record.proofs.merge(candidate);
        record.seeded = true;
        proofs_ += added;
        return Code::ok;
    }
    Code remember(std::string scope, std::string proof) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (scope.empty() || proof.empty())
            return Code::invalid;
        auto found = scopes_.find(scope);
        if (found != scopes_.end() && found->second.proofs.contains(proof))
            return Code::ok;
        if (proofs_ == limit_)
            return Code::capacity;
        scopes_.try_emplace(std::move(scope)).first->second.proofs.insert(std::move(proof));
        ++proofs_;
        return Code::ok;
    }
    Code verify(std::string scope, Strings values) const {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (scope.empty() || !valid_strings(values))
            return Code::invalid;
        auto found = scopes_.find(scope);
        for (auto const& proof : values.values)
            if (found == scopes_.end() || !found->second.proofs.contains(proof))
                return Code::missing_proof;
        return Code::ok;
    }
    Code reserve(std::string identity, std::string scope) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (identity.empty() || scope.empty())
            return Code::invalid;
        if (requests_.contains(identity))
            return Code::duplicate_request;
        if (requests_.size() >= limit_ || proofs_ >= limit_)
            return Code::capacity;
        auto state = transition(S::Free, E::Reserve);
        if (!state)
            return Code::invalid;
        requests_.emplace(std::move(identity), Request{std::move(scope), *state});
        ++active_;
        return Code::ok;
    }
    Code join(std::string identity) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        auto found = requests_.find(identity);
        if (found == requests_.end() || !active_)
            return Code::invalid_join;
        auto next = transition(found->second.state, E::Join);
        if (!next)
            return Code::invalid_join;
        found->second.state = *next;
        --active_;
        return Code::ok;
    }
    Code retain(Strings scopes) {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (!valid_strings(scopes))
            return Code::invalid;
        Set kept;
        for (auto& name : scopes.values)
            kept.insert(std::move(name));
        for (auto const& [_, request] : requests_)
            if (request.state == S::Live)
                kept.insert(request.scope);
        for (auto const& [_, request] : requests_)
            if (!kept.contains(request.scope) && !transition(request.state, E::Retire))
                return Code::active;
        for (auto at = requests_.begin(); at != requests_.end();) {
            if (!kept.contains(at->second.scope))
                at = requests_.erase(at);
            else
                ++at;
        }
        for (auto at = scopes_.begin(); at != scopes_.end();) {
            if (!kept.contains(at->first)) {
                proofs_ -= at->second.proofs.size();
                at = scopes_.erase(at);
            } else
                ++at;
        }
        return Code::ok;
    }
    Code clear() {
        if (auto code = admitted(); code != Code::ok)
            return code;
        if (active_)
            return Code::active;
        return retain({});
    }
};
}
