#pragma once
#include "owner_cell.hpp"
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <limits>
#include <type_traits>
#define SM_DEF "file_result_slot_phase.inc"
#include "jacquard/machine.hpp"
namespace pal::native_v1::execution::file_execution {
struct SlotPhase final : jacquard::FileResultSlotPhase::Machine<SlotPhase> {
    struct Rules {
        template <State F, Event E, State T>
        constexpr bool operator()(trans_t<F, E, T>, SlotPhase&) const noexcept {
            return true;
        }
    };
    using Hooks = jacquard::overload<Rules, jacquard::allow_all, jacquard::ignore_illegal>;
};
static_assert(SlotPhase::validate_rulebook());
struct Ticket {
    std::uint64_t slot = 0, incarnation = 0;
    friend bool operator==(Ticket, Ticket) = default;
};
// The FF lane retains a result slot until both the response and its metadata
// acknowledgement have been consumed. Only owning values cross the ABI.
// Atomic generated-phase transitions serialize its shared Lease writer;
// the owner never waits for a caller and never reclaims a caller's live loan.
template <class Output, class Input, std::size_t Capacity = 32> class RetainedSlots final {
    static_assert(std::is_nothrow_move_constructible_v<Output> &&
                  std::is_nothrow_move_constructible_v<Input>);
    using State = SlotPhase::State;
    using Event = SlotPhase::Event;
    static constexpr auto bits = 8u;
    static constexpr auto maximum = std::numeric_limits<std::uint64_t>::max() >> bits;
    struct Values {
        std::optional<Output> output;
        std::optional<Input> input;
    };
    struct Slot {
        std::atomic<std::uint64_t> word{static_cast<std::uint64_t>(State::Free)};
        Values values;
        lease::access::exclusive_access<Values, lease::access::shared> access;
        Slot() : access(lease::access::make_rw<lease::access::shared>(values)) {}
    };
    std::array<Slot, Capacity> slots_{};
    std::atomic<std::size_t> outstanding_{0};
    static std::optional<State> target(State state, Event event) noexcept {
        for (std::size_t i = 0; i < jacquard::FileResultSlotPhase::kNumEdges; ++i) {
            auto edge = jacquard::FileResultSlotPhase::edges()[i];
            if (edge.from == state && edge.event == event)
                return edge.to;
        }
        return {};
    }
    static std::uint64_t pack(std::uint64_t incarnation, State state) noexcept {
        return (incarnation << bits) | static_cast<std::uint64_t>(state);
    }
    bool step(Ticket ticket, State before, Event event) noexcept {
        if (ticket.slot >= Capacity || !ticket.incarnation)
            return false;
        auto after = target(before, event);
        if (!after)
            return false;
        auto expected = pack(ticket.incarnation, before);
        return slots_[ticket.slot].word.compare_exchange_strong(
            expected, pack(ticket.incarnation, *after), std::memory_order_acq_rel);
    }

  public:
    RetainedSlots() = default;
    RetainedSlots(RetainedSlots const&) = delete;
    ~RetainedSlots() {
        if (outstanding())
            std::terminate();
    }
    std::size_t outstanding() const noexcept {
        return outstanding_.load(std::memory_order_acquire);
    }
    std::optional<State> state(Ticket ticket) const noexcept {
        if (ticket.slot >= Capacity || !ticket.incarnation)
            return {};
        auto word = slots_[ticket.slot].word.load(std::memory_order_acquire);
        if ((word >> bits) != ticket.incarnation)
            return {};
        return static_cast<State>(word & ((1u << bits) - 1));
    }
    std::optional<Ticket> reserve(std::size_t first = 0, std::size_t last = Capacity) noexcept {
        if (first > last || last > Capacity)
            return {};
        for (std::size_t i = first; i < last; ++i) {
            auto before = slots_[i].word.load(std::memory_order_acquire);
            if (static_cast<State>(before & 255) != State::Free || (before >> bits) == maximum)
                continue;
            Ticket ticket{i, (before >> bits) + 1};
            auto after = target(State::Free, Event::Reserve);
            if (!after || !slots_[i].word.compare_exchange_strong(
                              before, pack(ticket.incarnation, *after), std::memory_order_acq_rel))
                continue;
            outstanding_.fetch_add(1, std::memory_order_release);
            return ticket;
        }
        return {};
    }
    bool refuse(Ticket ticket) noexcept {
        return step(ticket, State::Reserved, Event::Refuse) && release(ticket);
    }
    bool publish(Ticket ticket, Output output, bool acknowledgement = false) noexcept {
        if (!step(ticket, acknowledgement ? State::EndQueued : State::Reserved,
                  acknowledgement ? Event::Ack : Event::Fill))
            return false;
        slots_[ticket.slot].access.write(
            [&](Values& values) noexcept { values.output.emplace(std::move(output)); });
        if (!step(ticket, State::Filling, Event::Publish))
            std::terminate();
        return true;
    }
    std::optional<Output> take(Ticket ticket) noexcept {
        if (!step(ticket, State::Ready, Event::Take))
            return {};
        auto output = slots_[ticket.slot].access.write([](Values& values) noexcept {
            auto value = std::move(values.output);
            values.output.reset();
            return value;
        });
        if (!step(ticket, State::Taking, Event::TakeDone))
            std::terminate();
        return output;
    }
    bool send(Ticket ticket, Input input) noexcept {
        if (!step(ticket, State::Taken, Event::SendEnd))
            return false;
        slots_[ticket.slot].access.write(
            [&](Values& values) noexcept { values.input.emplace(std::move(input)); });
        if (!step(ticket, State::Sending, Event::EndDone))
            std::terminate();
        return true;
    }
    // Owner only. Caller publication has finished before EndQueued is visible.
    std::optional<Input> input(Ticket ticket) noexcept {
        if (state(ticket) != State::EndQueued)
            return {};
        return slots_[ticket.slot].access.write([](Values& values) noexcept {
            auto value = std::move(values.input);
            values.input.reset();
            return value;
        });
    }
    bool release(Ticket ticket) noexcept {
        if (!step(ticket, State::Taken, Event::Release))
            return false;
        outstanding_.fetch_sub(1, std::memory_order_release);
        return true;
    }
    // FF atomically withdraws interest before dropping a business node. If a
    // caller has won Sending, its accepted physical receipt gets the next turn
    // first. Keeping this credit until poll join also prevents early slot reuse.
    bool withdraw(Ticket ticket) noexcept {
        auto current = state(ticket);
        if (current == State::Discarding)
            return true;
        if (!current ||
            (*current != State::Reserved && *current != State::Ready && *current != State::Taken))
            return false;
        if (!step(ticket, *current, Event::Withdraw))
            return false;
        slots_[ticket.slot].access.write([](Values& values) noexcept {
            values.output.reset();
            values.input.reset();
        });
        return true;
    }
    // No producer/consumer loan may be reclaimed early. A completion/progress
    // task will retry an owner cleanup after a Taking/Sending handoff ends.
    bool discard(Ticket ticket) noexcept {
        auto current = state(ticket);
        if (!current)
            return false;
        if (*current == State::Discarding) {
            if (!step(ticket, State::Discarding, Event::Release))
                return false;
            outstanding_.fetch_sub(1, std::memory_order_release);
            return true;
        }
        if (*current == State::Ready) {
            auto unused = take(ticket);
            if (!unused)
                return false;
        } else if (*current == State::Reserved) {
            if (!step(ticket, State::Reserved, Event::Refuse))
                return false;
        } else if (*current == State::EndQueued) {
            auto unused = input(ticket);
            if (!step(ticket, State::EndQueued, Event::Drop))
                return false;
        } else if (*current != State::Taken)
            return false;
        return release(ticket);
    }
};
}
