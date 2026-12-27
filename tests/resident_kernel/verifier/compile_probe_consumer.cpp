// Accepted use: an external consumer builds the session through the frozen
// public surface only (no kernel-internal header).
#include "pal_native/resident.hpp"
#include "pal_native/owner_work.hpp"

#include <optional>
#include <type_traits>
#include <variant>
#include <vector>

using namespace pal::native_v1;

static_assert(std::variant_size_v<Event> == 7);
static_assert(std::variant_size_v<Terminal<SealRound>> == 2);
static_assert(std::is_same_v<Terminal<CloseTurn>, CloseReceipt>);
static_assert(!std::is_copy_constructible_v<Resident>);
static_assert(std::variant_size_v<OwnerWork> == 3);
static_assert(std::is_same_v<OwnerTerminal<ScanSources>, std::variant<OwnerEventBatch, Fault>>);

// A consumer that owns the edge and observer and drives one ingress/snapshot/join
// cycle compiles against the public declarations.
Drain drive(EffectPort& port, Observer& observer) {
    Resident resident{Limits{4, 8, 2}, {port.bind_effects(), observer.bind_observer()}};
    std::vector<UserInput> const inputs{{"m1", "hello", "binding"}};
    (void)resident.post(UserInput{inputs.front().message_id, inputs.front().text,
        inputs.front().binding});
    (void)resident.post(Barrier{"quiesce", true});
    (void)resident.post(Interrupt{Lease{"m1", TurnKind::chat, 1}});
    (void)resident.post(TaskFinished{Lease{"m1", TurnKind::chat, 1}});
    View const view = resident.snapshot();
    (void)view.admission(TurnKind::chat);
    return resident.stop_and_join();
}

// A single typed terminal per operation is visible to a consumer without
// inspecting kernel internals.
OutboxAccepted reply_id(Request<Reply> const& request) {
    OutboxAccepted accepted{request.input.text.value == 0 ? "zero" : "reply"};
    if (request.finish) request.finish(Terminal<Reply>{accepted});
    return accepted;
}

Drain close_session(Request<CloseTurn> const& request) {
    if (request.finish) {
        request.finish(CloseReceipt{MemoryClosed{}, ClosePoint::saved, std::nullopt});
    }
    return Drain{true, {}, std::nullopt};
}
