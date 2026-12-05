#pragma once
#include "pal_native/resident.hpp"
#include <variant>
#include <vector>

namespace pal::native_v1::live {
enum class ControlProbe {
    memory_maintenance,
    queued_inputs,
    compaction_active,
    background_eligible,
    effects_drained
};
struct ActiveOwnerValue {
    std::optional<Lease> owner;
};
struct AdmissionRevision {
    std::uint64_t value;
};
// Detached mailbox values. Callbacks and scheduler ownership remain inside
// LiveSession. Only the admitted operation's owning input crosses Portal.
using EffectInputValue = std::variant<Open, OpenBackground, Preflight, Interject, Generate, Compact,
                                      Accept, Invoke, SealRound, Reply, PresentUpdate, CloseTurn>;
using OwnerInputValue = std::variant<ScanSources, DispatchOwnerEvent, RunTimerCallback>;
struct EffectNoticeValue {
    std::uint64_t attempt;
    Ticket ticket;
    std::uint64_t round;
    EffectInputValue input;
};
struct CancelNoticeValue {
    Ticket ticket;
};
struct StopNoticeValue {
    Lease owner;
};
struct BackgroundNoticeValue {
    std::uint64_t reference;
    BackgroundReceipt receipt;
};
struct OwnerNoticeValue {
    std::uint64_t attempt;
    OwnerInputValue input;
};
struct DiscardOwnerValue {
    OwnerEventRef event;
};
struct DiscardTimerValue {
    std::uint64_t reference;
};
struct ControlClaimValue {
    ControlLease owner;
    ControlClaimReceipt receipt;
};
struct ControlReleaseValue {
    ControlLease owner;
    ControlReleaseDisposition disposition;
};
struct UserAdmissionValue {
    std::uint64_t reference;
    Enqueue outcome;
};
struct ChangedValue {};
struct StoppedValue {};
using NoticeValue =
    std::variant<EffectNoticeValue, CancelNoticeValue, StopNoticeValue, BackgroundNoticeValue,
                 TimerReceipt, OwnerNoticeValue, DiscardOwnerValue, DiscardTimerValue,
                 ControlClaimValue, ControlReleaseValue, ChangedValue, StoppedValue,
                 UserAdmissionValue>;
struct NoticeBatchValue {
    std::vector<NoticeValue> notices;
};
}
