#include "plan_driver.hpp"

#include "report.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <variant>

#include <unistd.h>

namespace pal::native_v1::demo {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kIdleTimeout = std::chrono::milliseconds{120000};
constexpr auto kPoll = std::chrono::milliseconds{2};

std::uint64_t to_nanoseconds(Clock::duration duration) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}

std::optional<Lease> lease_of(View const& view) {
    if (auto const* running = std::get_if<Running>(&view.phase)) {
        return running->owner;
    }
    if (auto const* finalizing = std::get_if<Finalizing>(&view.phase)) {
        return finalizing->owner;
    }
    return std::nullopt;
}

// A lease is compared by its whole identity: equal turn IDs with another generation or
// kind are another lease.
bool same_lease(Lease const& left, Lease const& right) {
    return left.turn_id == right.turn_id && left.kind == right.kind &&
           left.generation == right.generation;
}

bool idle_view(View const& view) {
    return std::holds_alternative<Idle>(view.phase) && view.pending_users == 0 && !view.other_work;
}

template <class Predicate>
bool wait_for_view(Resident& resident, std::chrono::milliseconds timeout, Predicate predicate) {
    auto const deadline = Clock::now() + timeout;
    while (true) {
        if (predicate(resident.snapshot())) {
            return true;
        }
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(kPoll);
    }
}

// A live lease for the work in progress. The driver waits for the coherent view to own
// one instead of reading once right after a nonblocking post.
std::optional<Lease> wait_for_live_lease(Resident& resident) {
    std::optional<Lease> lease;
    wait_for_view(resident, kIdleTimeout, [&lease](View const& view) {
        lease = lease_of(view);
        return lease.has_value();
    });
    return lease;
}

// Releases every gate this driver still holds, including on failure paths, so the
// resident can settle before the port is closed.
struct GateHoldings {
    PythonEdge& edge;
    std::vector<Gate> held;

    ~GateHoldings() {
        for (Gate const gate : held) {
            edge.release(gate);
        }
    }

    void take(Gate gate) {
        held.push_back(gate);
    }

    void release(Gate gate) {
        for (auto it = held.begin(); it != held.end(); ++it) {
            if (*it == gate) {
                held.erase(it);
                edge.release(gate);
                return;
            }
        }
    }
};

} // namespace

bool load_fixture_inputs(FixtureCorpus const& corpus, std::vector<UserInput>& inputs,
                         std::string& diagnostic) {
    inputs.clear();
    try {
        for (std::size_t index = 0;; ++index) {
            if (index >= kMaxFixtureInputs) {
                diagnostic = "the corpus exposes more than " + std::to_string(kMaxFixtureInputs) +
                             " ingress envelopes";
                return false;
            }
            auto const input = fixture_input(corpus, index);
            if (!input) {
                break;
            }
            inputs.push_back(*input);
        }
    } catch (std::exception const& failure) {
        diagnostic = std::string{"cannot read the verified corpus ingress: "} + failure.what();
        return false;
    }
    diagnostic.clear();
    return true;
}

DriveOutcome drive(Resident& resident, PythonEdge& edge, TraceForwarder const& tap,
                   std::vector<PlanStep> const& steps, DriveOptions const& options) {
    DriveOutcome outcome;
    GateHoldings gates{edge, {}};
    std::size_t next_input = options.first_input;
    std::optional<Lease> remembered;

    auto fail = [&outcome](std::string message) {
        outcome.failures.push_back(std::move(message));
        return outcome;
    };

    auto wait_for_settlement = [&] {
        // An idle snapshot may predate an accepted post. Require actual releases
        // (or acknowledged folds) for all ingress before letting stop discard it.
        return wait_for_view(resident, kIdleTimeout, [&](View const& view) {
            return tap.settled_inputs() >= outcome.posted_inputs && idle_view(view);
        });
    };

    for (PlanStep const& step : steps) {
        if (auto const* post = std::get_if<PostFixtures>(&step)) {
            std::size_t posted = 0;
            while (next_input < options.inputs.size() && posted < post->limit) {
                auto const started = Clock::now();
                Enqueue const enqueued = resident.post(Event{options.inputs[next_input]});
                outcome.dispatch_ns += to_nanoseconds(Clock::now() - started);
                if (enqueued != Enqueue::queued) {
                    return fail("ingress rejected envelope " + std::to_string(next_input) + " (" +
                                (enqueued == Enqueue::full        ? "full"
                                 : enqueued == Enqueue::closed    ? "closed"
                                 : enqueued == Enqueue::duplicate ? "duplicate"
                                                                  : "invalid") +
                                "); the resident never accepted the queued user");
                }
                ++next_input;
                ++posted;
                ++outcome.posted_inputs;
            }
            continue;
        }
        if (auto const* wait = std::get_if<WaitGateStep>(&step)) {
            if (!edge.wait_at(wait->gate)) {
                return fail(std::string{"fixture gate "} + std::string{gate_name(wait->gate)} +
                            " was not reached before the session closed");
            }
            gates.take(wait->gate);
            continue;
        }
        if (auto const* release = std::get_if<ReleaseGateStep>(&step)) {
            gates.release(release->gate);
            continue;
        }
        if (auto const* hold = std::get_if<NamedHold>(&step)) {
            if (resident.post(Event{Barrier{hold->name, hold->enabled}}) != Enqueue::queued) {
                return fail("the named hold '" + hold->name + "' could not be " +
                            (hold->enabled ? "enabled" : "cleared"));
            }
            // Enqueue success is not reduction: a probe or an observation may only assert
            // the declared barrier set once the coherent view shows this hold applied.
            bool const reduced = wait_for_view(resident, kIdleTimeout, [hold](View const& view) {
                bool const present = view.barriers.count(hold->name) != 0;
                return present == hold->enabled;
            });
            if (!reduced) {
                return fail("the named hold '" + hold->name + "' was not " +
                            (hold->enabled ? "applied" : "cleared") + " on the local view");
            }
            continue;
        }
        if (auto const* interrupt = std::get_if<PostInterrupt>(&step)) {
            auto const lease = interrupt->lease == LeaseSource::current
                                   ? wait_for_live_lease(resident)
                                   : remembered;
            if (!lease) {
                return fail("no lease is available for the scripted interrupt");
            }
            if (resident.post(Event{Interrupt{*lease}}) != Enqueue::queued) {
                return fail("the scripted interrupt could not be posted");
            }
            continue;
        }
        if (auto const* finished = std::get_if<PostTaskFinished>(&step)) {
            auto const lease = finished->lease == LeaseSource::current
                                   ? wait_for_live_lease(resident)
                                   : remembered;
            if (!lease) {
                return fail("no lease is available for the scripted task receipt");
            }
            if (resident.post(Event{TaskFinished{*lease}}) != Enqueue::queued) {
                return fail("the scripted task receipt could not be posted");
            }
            continue;
        }
        if (std::holds_alternative<RememberRunningLease>(step)) {
            auto const lease = wait_for_live_lease(resident);
            if (!lease) {
                return fail(
                    "no running lease was observed to remember before the observed timeout");
            }
            remembered = lease;
            continue;
        }
        if (std::holds_alternative<WaitIdle>(step)) {
            if (!wait_for_settlement()) {
                return fail("the session did not reach an idle phase before the observed timeout");
            }
            continue;
        }
        if (auto const* probe = std::get_if<ProbeAdmission>(&step)) {
            Admission const actual = admission(resident.snapshot(), probe->kind);
            if (actual != probe->expected) {
                return fail(std::string{"local admission probe returned '"} +
                            std::string{admission_name(actual)} + "' instead of '" +
                            std::string{admission_name(probe->expected)} + "'");
            }
            continue;
        }
        if (auto const* observe = std::get_if<ObserveQueuedUsers>(&step)) {
            bool const observed =
                wait_for_view(resident, kIdleTimeout, [observe](View const& view) {
                    if (view.pending_users < observe->at_least) {
                        return false;
                    }
                    return observe->without_lease ? !lease_of(view).has_value()
                                                  : lease_of(view).has_value();
                });
            if (!observed) {
                return fail(
                    observe->without_lease
                        ? "the posted envelope was never observed pending without a lease"
                        : "the posted envelope was never observed queued behind the running chat");
            }
            continue;
        }
        if (std::holds_alternative<WaitReserved>(step)) {
            if (!wait_for_view(resident, kIdleTimeout,
                               [](View const& view) { return lease_of(view).has_value(); })) {
                return fail("the queued chat never took its reservation after the holds cleared");
            }
            continue;
        }
        if (std::holds_alternative<WaitUsersConsumed>(step)) {
            auto const opening = wait_for_live_lease(resident);
            if (!opening) {
                return fail("no running lease owned the queued interjection");
            }
            bool second_lease = false;
            bool const settled = wait_for_view(resident, kIdleTimeout, [&](View const& view) {
                auto const current = lease_of(view);
                if (current && !same_lease(*current, *opening)) {
                    second_lease = true;
                    return true;
                }
                return view.pending_users == 0;
            });
            if (second_lease) {
                return fail("the queued interjection was admitted as a second lease instead of "
                            "being folded at the post-batch safe point");
            }
            if (!settled) {
                return fail(
                    "the queued interjection was not acknowledged before the observed timeout");
            }
            continue;
        }
        if (std::holds_alternative<RequireSuccessorOwnership>(step)) {
            if (!remembered) {
                return fail("no retained lease is available to present");
            }
            // The successor owns the reservation while its send is held at the gate.
            std::optional<Lease> successor;
            bool const owned = wait_for_view(resident, kIdleTimeout, [&](View const& view) {
                auto const current = lease_of(view);
                if (!current || same_lease(*current, *remembered)) {
                    return false;
                }
                successor = current;
                return true;
            });
            if (!owned) {
                return fail(
                    "no successor held the reservation while the duplicate receipt was presented");
            }
            // Rendezvous with the observed rejection itself: the duplicate receipt must be
            // reduced as stale for the retained lease while it names the running successor,
            // and that reduction must land before the gate is released.
            std::optional<StaleTaskReceipt> stale;
            auto const deadline = Clock::now() + kIdleTimeout;
            while (Clock::now() < deadline) {
                stale = tap.stale_task_receipt(*remembered);
                if (stale) {
                    break;
                }
                std::this_thread::sleep_for(kPoll);
            }
            if (!stale) {
                return fail("the duplicate task receipt was never reduced as a stale receipt for "
                            "the retained lease");
            }
            if (!same_lease(stale->expected, *successor)) {
                return fail("the stale task receipt named '" + stale->expected.turn_id +
                            "' instead of the running successor '" + successor->turn_id + "'");
            }
            if (stale->phase != ObservedPhase::running) {
                return fail("the stale task receipt was rejected in a phase other than running");
            }
            View const view = resident.snapshot();
            auto const current = lease_of(view);
            if (!current || same_lease(*current, *remembered)) {
                return fail(
                    "the duplicate receipt retargeted the retained lease instead of the successor");
            }
            continue;
        }
        if (std::holds_alternative<PostRemainingOneByOne>(step)) {
            while (next_input < options.inputs.size()) {
                auto const started = Clock::now();
                Enqueue const enqueued = resident.post(Event{options.inputs[next_input]});
                outcome.dispatch_ns += to_nanoseconds(Clock::now() - started);
                if (enqueued != Enqueue::queued) {
                    return fail("ingress rejected envelope " + std::to_string(next_input) +
                                " after a release");
                }
                ++next_input;
                ++outcome.posted_inputs;
                if (!wait_for_settlement()) {
                    return fail("a released turn never freed the reservation for the next opening");
                }
            }
            continue;
        }
        if (std::holds_alternative<PublishStopMarker>(step)) {
            if (!options.publish_stop_marker) {
                continue;
            }
            std::string diagnostic;
            if (!write_file_atomic(options.stop_marker, options.stop_marker_content, diagnostic)) {
                return fail("cannot publish the stop marker: " + diagnostic);
            }
            outcome.stopped_at_durable_point = true;
            continue;
        }
        if (std::holds_alternative<AwaitStopSignal>(step)) {
            // The writer must die here: only termination abandons the durable point
            // without substituting a clean save.
            for (;;) {
                ::pause();
            }
        }
    }
    if (outcome.posted_inputs && !wait_for_settlement()) {
        return fail("accepted fixture ingress did not settle before shutdown");
    }
    return outcome;
}

} // namespace pal::native_v1::demo
