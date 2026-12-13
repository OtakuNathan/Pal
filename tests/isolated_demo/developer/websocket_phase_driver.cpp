#include "websocket_phase.hpp"
#include <cstdlib>
#include <iostream>
#if defined(PAL_NATIVE_REQUIRE_NO_EXCEPTIONS) &&                                                   \
    (defined(__cpp_exceptions) || defined(__EXCEPTIONS))
#error "WebSocket phase test must compile with exceptions disabled"
#endif
using Machine = pal::native_v1::ws::phase_detail::ConnectionPhase;
using State = Machine::State;
using Event = Machine::Event;
using Evidence = Machine::UpgradeEvidence;
constexpr Evidence good{true, 101, true, true};

void check(bool value) {
    if (!value) {
        std::cerr << "WebSocket phase contract failed\n";
        std::abort();
    }
}
void reach(Machine& machine, State wanted) {
    switch (wanted) {
    case State::Fresh:
        break;
    case State::Upgrading:
        check(machine.dispatch<Event::Begin>());
        break;
    case State::Open:
        check(machine.dispatch<Event::Begin>());
        check(machine.dispatch(good));
        break;
    case State::Closed:
        check(machine.dispatch<Event::Detach>());
        break;
    case State::Stopping:
        check(machine.dispatch<Event::Stop>());
        break;
    default:
        check(false);
    }
    check(machine.state() == wanted);
}
template <class Dispatch>
void verify(State before, bool allowed, State after, Dispatch&& dispatch) {
    Machine machine;
    reach(machine, before);
    auto rejects = machine.rejects();
    check(dispatch(machine) == allowed);
    check(machine.state() == (allowed ? after : before));
    check(machine.rejects() == rejects + (allowed ? 0 : 1));
}
int main() {
    constexpr State states[] = {State::Fresh, State::Upgrading, State::Open, State::Closed,
                                State::Stopping};
    unsigned tested = 0;
    for (auto state : states) {
        verify(state, state == State::Fresh, State::Upgrading,
               [](Machine& m) { return m.dispatch<Event::Begin>(); });
        ++tested;
        verify(state, true, state == State::Stopping ? State::Stopping : State::Closed,
               [](Machine& m) { return m.dispatch<Event::Detach>(); });
        ++tested;
        verify(state, state != State::Stopping, State::Stopping,
               [](Machine& m) { return m.dispatch<Event::Stop>(); });
        ++tested;
        // Every combination of the actual runtime receipt fields. Only the
        // complete successful evidence can enter Open, and only from Upgrading.
        for (unsigned bits = 0; bits < 16; ++bits) {
            Evidence e{bool(bits & 1), bits & 2 ? 101u : 401u, bool(bits & 4), bool(bits & 8)};
            verify(state, state == State::Upgrading && bits == 15, State::Open,
                   [&](Machine& m) { return m.dispatch(e); });
            ++tested;
        }
    }
    // A late successful handshake after teardown cannot revive ownership.
    Machine late;
    check(late.dispatch<Event::Begin>());
    check(late.dispatch<Event::Stop>());
    check(!late.dispatch(good));
    check(late.dispatch<Event::Detach>());
    check(late.state() == State::Stopping);
    check(!late.dispatch<Event::Begin>());
    check(!late.dispatch<Event::Stop>());
    std::cout << tested << " phase/event/evidence cases passed\n";
}
