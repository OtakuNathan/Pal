#pragma once
#include "pal_native/compact_admission_values.hpp"
#define SM_DEF "compact_admission_phase.inc"
#include "jacquard/machine.hpp"

namespace pal::native_v1::model::compact {
struct Machine final : jacquard::CompactAdmissionPhase::Machine<Machine> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, Machine&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(Machine::validate_rulebook());

// Owned by one compact invocation. Only receipts return here; request values
// and in-flight provider operations stay with their respective owners.
class [[gnu::visibility("default")]] Admission {
    using State = Machine::State;
    using Event = Machine::Event;
    Machine machine_;
    Tokens window_, maximum_, standard_, target_{};
    bool has_pending_, includes_tail_, premium_{}, spent_{};

    static Step invalid() noexcept;
    template <Event E> Step advance() noexcept;
    Step reject(std::string_view reason) noexcept;
    Step allow_describe() noexcept;

  public:
    Admission(TokenCount window, TokenCount maximum, TokenCount standard, bool pending,
              bool tail) noexcept;
    Admission(Admission const&) = delete;
    Admission& operator=(Admission const&) = delete;
    Step source(TokenCount count, TokenCount target) noexcept;
    // The endpoint policy omits the standard ceiling only for a route
    // without a tier or with explicit long-context pricing permission.
    Step resident_source(TokenCount count, TokenCount target) noexcept;
    Step pending(TokenCount estimate, TokenCount target) noexcept;
    Step pending_count(TokenCount count) noexcept;
    bool describing() const noexcept;
    ProgramEffect program_effect() const noexcept;
    Step described() noexcept;
    Step submission_target() const noexcept;
    Step submitted() noexcept;
    bool awaits(CountStage stage) const noexcept;
    Step successor_count(TokenCount count, TokenCount target) noexcept;
    Step binding(bool same_adapter) noexcept;
    Step successor(TokenCount count, TokenCount target, bool same_adapter) noexcept;
    FailureDisposition failed(bool possibly_submitted) noexcept;
};
}
