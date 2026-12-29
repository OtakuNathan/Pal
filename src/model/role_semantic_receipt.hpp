#pragma once
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <set>
#include <string>
#include <thread>
#include <vector>
#define SM_DEF "role_semantic_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::role_semantic {
inline constexpr unsigned contract_version = 1;
enum class Kind : unsigned { invalid, retry, accept, advice, attempt, update, terminal };
enum class Code : unsigned {
    ok,
    invalid_version,
    wrong_thread,
    retry,
    accept,
    advice,
    attempt,
    sequence,
    missing_terminal,
    terminal_attempts,
    retry_identity,
    response
};
struct Frame {
    Kind kind = Kind::invalid;
    bool valid = false;
    std::string identity;
    std::uint64_t number{}, delay{}, reason{};
    bool response_valid = true;
};
struct Identities {
    std::vector<std::string> values;
};
struct Receipt {
    Code code = Code::ok;
    std::string identity;
    bool explicit_attempts = false;
};
using Phase = jacquard::RoleSemanticPhase;
using S = Phase::State;
using E = Phase::Event;
inline std::optional<S> transition(S from, E event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
inline bool attempt_identity(std::string_view value) noexcept {
    if (value.empty() || value.size() > 128)
        return false;
    for (auto ch : value)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
              ch == '_' || ch == '-'))
            return false;
    return true;
}
class Owner final {
    const bool valid_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::string request_id_, retry_origin_, accepted_;
    std::uint64_t sequence_{}, retry_index_{};
    std::set<std::string, std::less<>> attempts_;
    S state_ = S::Before;
    Code admitted() const noexcept {
        if (!valid_)
            return Code::invalid_version;
        return std::this_thread::get_id() == thread_ ? Code::ok : Code::wrong_thread;
    }
    bool allowed(E event) const noexcept {
        return transition(state_, event).has_value();
    }
    void advance(E event) noexcept {
        state_ = *transition(state_, event);
    }
    std::string retry_identity() const {
        return retry_origin_ + "-retry-" + std::to_string(retry_index_);
    }

  public:
    Owner(unsigned version, std::string request_id)
        : valid_(version == contract_version && !request_id.empty()),
          request_id_(std::move(request_id)) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    Receipt observe(Frame value) {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        switch (value.kind) {
        case Kind::retry:
            if (!value.valid || !allowed(E::Retry) || sequence_ ||
                !attempt_identity(value.identity) || value.number != retry_index_ ||
                value.delay < 500 || value.delay > 40000 || value.reason > 16 ||
                retry_index_ == std::numeric_limits<std::uint64_t>::max())
                return {Code::retry};
            if (!retry_origin_.empty() && value.identity != retry_identity())
                return {Code::retry_identity};
            if (retry_origin_.empty())
                retry_origin_ = std::move(value.identity);
            ++retry_index_;
            advance(E::Retry);
            return {};
        case Kind::accept: {
            auto identity = value.identity.empty() ? request_id_ : std::move(value.identity);
            if (!value.valid || !allowed(E::Accept) || identity.empty() ||
                (!retry_origin_.empty() && identity != retry_identity()))
                return {Code::accept};
            accepted_ = identity;
            advance(E::Accept);
            return {Code::ok, std::move(identity)};
        }
        case Kind::advice:
            if (!value.valid || !allowed(E::Advice) || sequence_ || retry_index_)
                return {Code::advice};
            advance(E::Advice);
            return {};
        case Kind::attempt:
            if (!value.valid || !allowed(E::Attempt) || accepted_.empty() ||
                !attempt_identity(value.identity) || attempts_.contains(value.identity) ||
                (attempts_.empty() && value.identity != accepted_))
                return {Code::attempt};
            attempts_.insert(std::move(value.identity));
            advance(E::Attempt);
            return {};
        case Kind::update:
        case Kind::terminal: {
            const auto event = value.kind == Kind::terminal ? E::Finish : E::Update;
            if (!value.valid || !allowed(event) || value.number != sequence_ ||
                sequence_ == std::numeric_limits<std::uint64_t>::max())
                return {Code::sequence};
            if (!value.response_valid)
                return {Code::response};
            ++sequence_;
            advance(event);
            return {};
        }
        case Kind::invalid:
            return {Code::sequence};
        }
        return {Code::sequence};
    }
    Receipt finish(Identities identities) {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        if (!allowed(E::Join))
            return {Code::missing_terminal};
        if (!attempts_.empty())
            for (auto const& id : identities.values)
                if (!attempts_.contains(id))
                    return {Code::terminal_attempts};
        advance(E::Join);
        return {Code::ok, {}, !attempts_.empty()};
    }
};
}
