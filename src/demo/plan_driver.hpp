#pragma once

#include "pal_native/python_edge.hpp"
#include "pal_native/resident.hpp"
#include "run_plan.hpp"
#include "stale_receipts.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace pal::native_v1::demo {

inline constexpr std::size_t kMaxFixtureInputs = 65536;

// Forwards every native observation once while its Trace is valid, and keeps the
// typed rejected reductions the scripted programs must rendezvous with. Observation is
// out of band: it neither drives a transition nor becomes L1.
class TraceForwarder final {
  private:
    ::pal::native_v1::ResidentSlot<::pal::native_v1::Observer, TraceForwarder> observer_slot_{this};

  public:
    [[nodiscard]] auto bind_observer() {
        return observer_slot_.bind_observer();
    }
    explicit TraceForwarder(PythonEdge& edge) noexcept : edge_{edge} {}

    void observe(Trace trace) noexcept {
        edge_.observe_native(trace);
        receipts_.observe(trace.observation);
        if (std::holds_alternative<TraceEvent<Mark::released, Lease>>(trace.observation)) {
            settled_inputs_.fetch_add(1, std::memory_order_release);
        } else if (auto const* folded =
                       std::get_if<TraceEvent<Mark::safe_point, TraceEffect, Merged>>(
                           &trace.observation)) {
            settled_inputs_.fetch_add(folded->status.acknowledged_prefix,
                                      std::memory_order_release);
        }
    }

    std::optional<StaleTaskReceipt> stale_task_receipt(Lease const& presented) const {
        return receipts_.task_receipt_for(presented);
    }

    bool stale_receipts_overflowed() const {
        return receipts_.overflowed();
    }
    std::uint64_t settled_inputs() const noexcept {
        return settled_inputs_.load(std::memory_order_acquire);
    }

  private:
    PythonEdge& edge_;
    StaleReceiptRecorder receipts_;
    std::atomic<std::uint64_t> settled_inputs_{0};
};

// Read the verified corpus' indexed ingress envelopes. False plus a diagnostic when
// the corpus cannot be read or exposes an implausible number of envelopes.
bool load_fixture_inputs(FixtureCorpus const&, std::vector<UserInput>&, std::string& diagnostic);

struct DriveOptions {
    std::vector<UserInput> inputs;
    std::size_t first_input{0};
    std::filesystem::path stop_marker; // published only when publish_stop_marker
    std::string stop_marker_content;
    bool publish_stop_marker{false};
};

struct DriveOutcome {
    std::uint64_t posted_inputs{0};
    std::uint64_t dispatch_ns{0};
    bool stopped_at_durable_point{false};
    std::vector<std::string> failures;

    bool ok() const {
        return failures.empty();
    }
};

// Executes the scripted plan from the driver thread only: posts corpus envelopes as
// ingress, injects the plan's control events from live leases, honours the fixture
// rendezvous and releases every gate it took on all exit paths. Because enqueue success
// is not reduction, every step that asserts a state waits for the coherent view (or for
// the typed observation it names) instead of reading once. It never drives a resident
// transition itself, so a waiting Python effect leaves the loop available.
DriveOutcome drive(Resident&, PythonEdge&, TraceForwarder const&, std::vector<PlanStep> const&,
                   DriveOptions const&);

} // namespace pal::native_v1::demo
