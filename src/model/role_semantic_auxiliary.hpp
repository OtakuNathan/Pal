#pragma once
#include <optional>
#include <string>
#include <thread>
#define SM_DEF "role_semantic_aux_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::role_semantic_aux {
inline constexpr unsigned contract_version = 1;
enum class Kind : unsigned { invalid, started, preflight, count, compact, transaction };
enum class Code : unsigned {
    ok,
    invalid_version,
    wrong_thread,
    duplicate,
    missing,
    preflight,
    count,
    compact,
    transaction,
    changed_endpoint
};
struct Frame {
    Kind kind = Kind::invalid;
    bool valid = false;
    std::string endpoint, model, shape;
};
struct Receipt {
    Code code = Code::ok;
    bool received = false;
};
using Phase = jacquard::RoleSemanticAuxPhase;
using S = Phase::State;
using E = Phase::Event;
inline std::optional<S> transition(S from, E event) noexcept {
    for (auto edge : Phase::Tab::kEdges)
        if (edge.from == from && edge.event == event)
            return edge.to;
    return {};
}
class Owner final {
    const Kind operation_;
    const bool valid_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::string endpoint_, model_, shape_;
    S state_ = S::Before;
    Code admitted() const noexcept {
        return !valid_                                 ? Code::invalid_version
               : std::this_thread::get_id() != thread_ ? Code::wrong_thread
                                                       : Code::ok;
    }
    Code invalid() const noexcept {
        switch (operation_) {
        case Kind::preflight:
            return Code::preflight;
        case Kind::count:
            return Code::count;
        case Kind::compact:
            return Code::compact;
        case Kind::transaction:
            return Code::transaction;
        default:
            return Code::invalid_version;
        }
    }

  public:
    Owner(unsigned version, unsigned operation, std::string endpoint, std::string model,
          std::string shape)
        : operation_(static_cast<Kind>(operation)),
          valid_(version == contract_version &&
                 operation >= static_cast<unsigned>(Kind::preflight) &&
                 operation <= static_cast<unsigned>(Kind::transaction) && !endpoint.empty() &&
                 !model.empty() && !shape.empty()),
          endpoint_(std::move(endpoint)), model_(std::move(model)), shape_(std::move(shape)) {}
    Owner(Owner const&) = delete;
    Owner& operator=(Owner const&) = delete;
    Receipt observe(Frame frame) {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        if (frame.kind == Kind::started) {
            auto next = transition(state_, E::Accept);
            if (!next)
                return {Code::duplicate};
            if (!frame.valid)
                return {invalid()};
            state_ = *next;
            return {};
        }
        auto next = transition(state_, E::Receive);
        if (!next)
            return {Code::duplicate};
        if (!frame.valid || frame.kind != operation_)
            return {invalid()};
        if (operation_ == Kind::preflight && frame.model != model_)
            return {Code::preflight};
        if (operation_ == Kind::transaction &&
            (frame.endpoint != endpoint_ || frame.model != model_ || frame.shape != shape_))
            return {Code::changed_endpoint};
        state_ = *next;
        return {Code::ok, true};
    }
    Receipt finish() {
        if (auto code = admitted(); code != Code::ok)
            return {code};
        auto next = transition(state_, E::Join);
        if (!next)
            return {Code::missing};
        state_ = *next;
        return {Code::ok, true};
    }
};
}
