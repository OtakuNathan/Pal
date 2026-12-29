#include "compact_admission.hpp"

namespace pal::native_v1::model::compact {
Step Admission::invalid() noexcept {
    return {Action::refused, 0, "Compact admission received an out-of-order receipt"};
}
template <Admission::Event E> Step Admission::advance() noexcept {
    if (!machine_.dispatch<E>())
        return invalid();
    switch (machine_.state()) {
    case State::Pending:
        return {Action::prepare_pending, target_};
    case State::PendingCount:
        return {Action::count_pending, target_};
    case State::Describe:
        return {Action::describe, target_};
    case State::Submit:
        return {Action::submit, target_};
    case State::Successor:
        return {Action::verify_successor, target_};
    case State::Binding:
        return {Action::check_binding, target_};
    case State::Complete:
        return {Action::complete, target_};
    default:
        return invalid();
    }
}
Step Admission::reject(std::string_view reason) noexcept {
    if (!machine_.dispatch<Event::Reject>())
        return invalid();
    return {Action::refused, 0, reason};
}
Step Admission::allow_describe() noexcept {
    if (premium_ && includes_tail_)
        return reject("Native compact tail exceeds the standard input tier");
    return advance<Event::AllowDescribe>();
}
Admission::Admission(TokenCount window, TokenCount maximum, TokenCount standard, bool pending,
                     bool tail) noexcept
    : window_(window.value), maximum_(maximum.value), standard_(standard.value),
      has_pending_(pending), includes_tail_(tail) {}
Step Admission::resident_source(TokenCount count, TokenCount target) noexcept {
    if (machine_.state() != State::Source)
        return invalid();
    if (standard_ && count.value > standard_)
        return reject("Native compact source exceeds the authorized standard input tier");
    return source(count, target);
}
Step Admission::source(TokenCount count, TokenCount target) noexcept {
    if (machine_.state() != State::Source)
        return invalid();
    if (count.value >= window_ || (maximum_ && count.value > maximum_))
        return reject("Native compact source exceeds the model context window");
    target_ = target.value;
    premium_ = standard_ && count.value > standard_;
    return has_pending_ ? advance<Event::PreparePending>() : allow_describe();
}
Step Admission::pending(TokenCount estimate, TokenCount target) noexcept {
    if (machine_.state() != State::Pending)
        return invalid();
    target_ = target.value;
    return needs_pending_count(estimate.value, target.value) ? advance<Event::CountPending>()
                                                             : allow_describe();
}
Step Admission::pending_count(TokenCount count) noexcept {
    if (machine_.state() != State::PendingCount)
        return invalid();
    if (count.value >= target_)
        return reject("Pending input already fills the next request budget");
    return allow_describe();
}
ProgramEffect Admission::program_effect() const noexcept {
    switch (machine_.state()) {
    case State::Source:
        return ProgramEffect::source;
    case State::Pending:
        return ProgramEffect::pending;
    case State::Describe:
        return ProgramEffect::describe;
    case State::Submit:
        return ProgramEffect::submit;
    case State::Successor:
        return ProgramEffect::successor;
    case State::Binding:
        return ProgramEffect::binding;
    default:
        return ProgramEffect::invalid;
    }
}
bool Admission::describing() const noexcept {
    return machine_.state() == State::Describe;
}
Step Admission::described() noexcept {
    if (machine_.state() != State::Describe)
        return invalid();
    if (!target_)
        return reject("Native compact target input budget unavailable");
    return advance<Event::Authorize>();
}
Step Admission::submission_target() const noexcept {
    return machine_.state() == State::Submit ? Step{Action::submit, target_} : invalid();
}
Step Admission::submitted() noexcept {
    auto step = advance<Event::Submitted>();
    if (step.action == Action::verify_successor)
        spent_ = premium_;
    return step;
}
bool Admission::awaits(CountStage stage) const noexcept {
    switch (stage) {
    case CountStage::source:
        return machine_.state() == State::Source;
    case CountStage::pending:
        return machine_.state() == State::Pending;
    case CountStage::successor:
        return machine_.state() == State::Successor;
    }
    return false;
}
Step Admission::successor_count(TokenCount count, TokenCount target) noexcept {
    if (machine_.state() != State::Successor)
        return invalid();
    if (target.value && count.value > target.value)
        return reject("Native compact output exceeds the next request budget");
    return advance<Event::CheckSuccessor>();
}
Step Admission::binding(bool same_adapter) noexcept {
    if (machine_.state() != State::Binding)
        return invalid();
    if (!same_adapter)
        return reject("Endpoint adapter changed during compaction; retry with the current binding");
    return advance<Event::Accept>();
}
Step Admission::successor(TokenCount count, TokenCount target, bool same_adapter) noexcept {
    auto step = successor_count(count, target);
    if (step.action != Action::check_binding)
        return step;
    return binding(same_adapter);
}
FailureDisposition Admission::failed(bool possibly_submitted) noexcept {
    auto state = machine_.state();
    if (state == State::Submit && possibly_submitted)
        spent_ = premium_;
    if (state != State::Complete && state != State::Refused && !machine_.dispatch<Event::Reject>())
        return FailureDisposition::invalid;
    return spent_ ? FailureDisposition::premium : FailureDisposition::ordinary;
}
}
