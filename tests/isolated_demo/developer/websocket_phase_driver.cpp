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
class Trial {
    Machine machine_;
    State before_;

    void expect(bool applied, bool allowed, State after) const {
        check(applied == allowed);
        check(machine_.state() == (allowed ? after : before_));
        check(machine_.rejects() == (allowed ? 0u : 1u));
    }

  public:
    explicit Trial(State wanted) : before_(wanted) {
        switch (wanted) {
        case State::Fresh:
            break;
        case State::Upgrading:
            check(machine_.dispatch<Event::Begin>());
            break;
        case State::Open:
            check(machine_.dispatch<Event::Begin>());
            check(machine_.dispatch(good));
            break;
        case State::Closed:
            check(machine_.dispatch<Event::Detach>());
            break;
        case State::Stopping:
            check(machine_.dispatch<Event::Stop>());
            break;
        default:
            check(false);
        }
        check(machine_.state() == wanted);
        check(machine_.rejects() == 0);
    }

    template <Event event> void verify(bool allowed, State after) {
        expect(machine_.dispatch<event>(), allowed, after);
    }

    void verify_upgrade(Evidence evidence, bool allowed) {
        expect(machine_.dispatch(evidence), allowed, State::Open);
    }
};

int main() {
    constexpr State states[] = {State::Fresh, State::Upgrading, State::Open, State::Closed,
                                State::Stopping};
    unsigned tested = 0;
    for (auto state : states) {
        Trial(state).verify<Event::Begin>(state == State::Fresh, State::Upgrading);
        ++tested;
        Trial(state).verify<Event::Detach>(true, state == State::Stopping ? State::Stopping
                                                                          : State::Closed);
        ++tested;
        Trial(state).verify<Event::Stop>(state != State::Stopping, State::Stopping);
        ++tested;
        // Every combination of the actual runtime receipt fields. Only the
        // complete successful evidence can enter Open, and only from Upgrading.
        for (unsigned bits = 0; bits < 16; ++bits) {
            Evidence e{bool(bits & 1), bits & 2 ? 101u : 401u, bool(bits & 4), bool(bits & 8)};
            Trial(state).verify_upgrade(e, state == State::Upgrading && bits == 15);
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
