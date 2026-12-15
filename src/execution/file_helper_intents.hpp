#pragma once
#include "file_mutation_service.hpp"
namespace pal::native_v1::execution::file_mutation {
struct Prepared {
    std::uint64_t intent = 0;
    bool expected = false;
    file_buffer::Buffer before;
    file_text::Result plan;
    logical::Ranges covered;
    std::vector<std::string> parents;
    std::optional<Result> refusal;
};
// The existing host ABI is synchronous and its successful return confirms a
// committed replacement. Ambiguous disconnects/errors never confirm no effect.
enum class HelperKind : std::uint64_t {
    confirmed,
    conflict,
    not_started,
    unknown,
    applied_failure
};
struct Claimed {
    bool accepted = false;
    std::optional<Result> refusal;
};
struct HelperClaim {
    std::uint64_t intent;
};
struct HelperCompletion {
    std::uint64_t intent, kind;
    bool directory_synced = false;
};
class Intents final {
    struct Slot {
        std::uint64_t stamp = 0;
        std::unique_ptr<Context> context;
        file_cancellation::Control control;
    };
    std::array<Slot, 32> slots_{};
    std::uint64_t next_ = 1;
    static bool same(file_cancellation::Control const& a,
                     file_cancellation::Control const& b) noexcept {
        return a && b && &*a == &*b;
    }

  public:
    Intents() = default;
    Intents(Intents const&) = delete;
    ~Intents() {
        // Lane teardown follows the physical return of every pinned host frame.
        for (auto& slot : slots_) {
            if (!slot.context)
                continue;
            if (slot.context->flow.state() == Flow::State::Admitted)
                require(slot.context->flow.dispatch<Flow::Event::Join>());
            fail(*slot.context, Failure::commit);
        }
    }
    // Caller owns a scoped native pin until the physical host callback returns.
    // The pool owns all business context; Python receives only a stamped token
    // and the owning byte values required by the protected host ABI.
    logical::Receipt<Prepared> hold(Result value, file_cancellation::Control control) noexcept {
        using R = logical::Receipt<Prepared>;
        struct Decline {
            Result& value; // Scoped, non-escaping borrow of this owning argument.
            ~Decline() {
                if (value.context && value.context->flow.state() != Flow::State::Refused &&
                    value.context->flow.state() != Flow::State::Published)
                    fail(*value.context, Failure::owner);
            }
        } decline{value};
        if (value.context && value.context->failure == Failure::none &&
            value.context->flow.state() != Flow::State::Planned)
            return {logical::Code::invalid};
        if (!value.context || value.context->failure != Failure::none) {
            Prepared refused;
            refused.refusal.emplace(std::move(value));
            return {logical::Code::ok, std::move(refused)};
        }
        if (!control)
            return {logical::Code::invalid};
        auto kind = file_cancellation::kind(control);
        if (kind != file_cancellation::Kind::none) {
            value.context->effect.cancellation = kind;
            fail(*value.context, Failure::cancelled);
            Prepared refused;
            refused.refusal.emplace(std::move(value));
            return {logical::Code::ok, std::move(refused)};
        }
        if (!next_)
            return {logical::Code::overflow};
        for (auto& slot : slots_) {
            if (slot.context)
                continue;
            Prepared prepared;
            auto& context = *value.context;
            prepared.expected = !context.created;
            auto before = file_buffer::view(context.request.text.observed);
            if (!prepared.before.append(before.data(), before.size()))
                return {logical::Code::allocation_failed};
            // Plan/presentation values leave the owner before effects. The native
            // continuation retains the immutable digests and line facts needed to
            // publish or reconcile; it never needs the Python DTO back.
            prepared.plan = std::move(context.plan);
            context.plan = {};
            context.plan.before_digest = prepared.plan.before_digest;
            context.plan.after_digest = prepared.plan.after_digest;
            context.plan.total = prepared.plan.total;
            context.plan.match_count = prepared.plan.match_count;
            prepared.covered = std::move(context.request.text.covered);
            if (context.grant)
                prepared.parents = std::move(context.grant->result_ids);
            prepared.intent = next_++;
            slot.stamp = prepared.intent;
            slot.control = std::move(control);
            slot.context = std::move(value.context);
            return R{logical::Code::ok, std::move(prepared)};
        }
        return {logical::Code::full};
    }
    template <class Sink> bool inspect(std::uint64_t intent, Sink sink) const noexcept {
        for (auto const& slot : slots_)
            if (slot.context && slot.stamp == intent) {
                sink(*slot.context);
                return true;
            }
        return false;
    }
    template <class Admit>
    logical::Receipt<Claimed> claim(std::uint64_t intent, file_cancellation::Control const& control,
                                    Admit admission) noexcept {
        if (!intent)
            return {logical::Code::invalid};
        for (auto& slot : slots_) {
            if (!slot.context || slot.stamp != intent)
                continue;
            if (!same(slot.control, control) || slot.context->flow.state() != Flow::State::Planned)
                return {logical::Code::invalid};
            auto& value = *slot.context;
            auto cancellation = file_cancellation::kind(slot.control);
            auto status = cancellation == file_cancellation::Kind::none
                              ? guard(admission, value)
                              : logical::Status{logical::Code::ok, false};
            if (cancellation != file_cancellation::Kind::none || status.code != logical::Code::ok ||
                !status.value) {
                value.owner_code = status.code;
                value.effect.cancellation = cancellation;
                fail(value, cancellation == file_cancellation::Kind::none ? Failure::owner
                                                                          : Failure::cancelled);
                Result refusal{std::move(slot.context)};
                slot.control = {};
                slot.stamp = 0;
                return {logical::Code::ok, {false, std::move(refusal)}};
            }
            require(value.flow.dispatch<Flow::Event::Admit>());
            // Unknown is recorded before the cold host call is allowed to start.
            value.effect.stage = file_commit::Stage::backend;
            value.effect.uv_error = UV_EAGAIN;
            value.effect.work_started = true;
            return {logical::Code::ok, {true, {}}};
        }
        return {logical::Code::stale};
    }
    logical::Receipt<Result> finish(HelperCompletion completion,
                                    file_cancellation::Control const& control) noexcept {
        if (!completion.intent ||
            completion.kind > static_cast<std::uint64_t>(HelperKind::applied_failure))
            return {logical::Code::invalid};
        for (auto& slot : slots_) {
            if (!slot.context || slot.stamp != completion.intent)
                continue;
            if (!same(slot.control, control) || slot.context->flow.state() != Flow::State::Admitted)
                return {logical::Code::invalid};
            auto value = std::move(slot.context);
            auto cancellation = file_cancellation::kind(slot.control);
            slot.control = {};
            slot.stamp = 0;
            auto kind = static_cast<HelperKind>(completion.kind);
            auto& effect = value->effect;
            effect = {};
            effect.applied = kind == HelperKind::confirmed || kind == HelperKind::applied_failure;
            effect.directory_synced = effect.applied && completion.directory_synced;
            effect.work_started = kind != HelperKind::not_started;
            if (kind == HelperKind::conflict)
                effect.stage = file_commit::Stage::changed;
            else if (kind != HelperKind::confirmed) {
                effect.stage = file_commit::Stage::backend;
                effect.uv_error = UV_EIO;
            }
            effect.cancellation = cancellation;
            require(value->flow.dispatch<Flow::Event::Join>());
            if (cancellation != file_cancellation::Kind::none)
                fail(*value, Failure::cancelled);
            else if (kind != HelperKind::confirmed)
                fail(*value, Failure::commit);
            return {logical::Code::ok, {std::move(value)}};
        }
        return {logical::Code::stale};
    }
    template <class Sink>
    std::uint64_t release(file_cancellation::Control const& control, Sink sink) noexcept {
        std::uint64_t count = 0;
        for (auto& slot : slots_) {
            if (!slot.context || !same(slot.control, control))
                continue;
            if (slot.context->flow.state() == Flow::State::Admitted)
                require(slot.context->flow.dispatch<Flow::Event::Join>());
            slot.context->effect.cancellation = file_cancellation::kind(slot.control);
            fail(*slot.context, slot.context->effect.cancellation == file_cancellation::Kind::none
                                    ? Failure::commit
                                    : Failure::cancelled);
            sink(*slot.context);
            slot.context.reset();
            slot.control = {};
            slot.stamp = 0;
            ++count;
        }
        return count;
    }
};
}
