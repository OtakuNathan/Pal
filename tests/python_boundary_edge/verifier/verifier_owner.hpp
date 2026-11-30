#pragma once

// Verifier-owned interpreter-owner double for the python_boundary_edge contract
// checks. It is written independently of the developer corpus double and is compiled
// only into the verifier executable: the production seam is open_portal_owner (the
// pinned Portal binding), which python_edge.hpp forbids substituting.
//
// The double records only what the edge promises to control: which owner call ran,
// whether a fixture gate was honoured, and the evidence/lifecycle calls that must
// happen exactly once at teardown. Teardown counters live in a ledger the test owns,
// so the destructor path can be observed after the session itself is gone.

#include "edge/edge_owner.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace pal::native_v1::verifier {

struct Ledger {
    std::mutex mutex;
    int finishes = 0;
    int aborts = 0;
    int shutdowns = 0;

    void observe_finish() {
        std::lock_guard<std::mutex> lock(mutex);
        ++finishes;
    }
    void observe_abort() {
        std::lock_guard<std::mutex> lock(mutex);
        ++aborts;
    }
    void observe_shutdown() {
        std::lock_guard<std::mutex> lock(mutex);
        ++shutdowns;
    }
};

class ScriptedOwner final : public edge::Owner {
public:
    explicit ScriptedOwner(std::shared_ptr<Ledger> ledger = std::make_shared<Ledger>())
        : ledger_(std::move(ledger)) {}

    std::shared_ptr<Ledger> ledger() const { return ledger_; }

    // ---- controls (set before the effect is submitted) ----------------------
    // open() reaches the model_stream_open occurrence and honours arrive(); a closed
    // session makes arrive() false, which this owner reports as an unapplied
    // cancellation instead of pretending the operation ran.
    bool stop_open_at_gate = false;
    bool hold_generate = false;
    Point open_point{Persistence::saved};
    Point seal_point{Persistence::saved};
    OutboxAccepted outbox{"reply:verifier"};
    Preflight::Result advice{Prepared{}};
    std::variant<Batch, Answer> contribution{
        Batch{BatchRef{11}, std::vector<CallId>{CallId{"call:1"}}, std::monostate{}}};
    CloseReceipt close_receipt{MemoryClosed{}, ClosePoint::saved, std::nullopt};
    ClosePoint shutdown_point = ClosePoint::saved;
    std::uint64_t next_draft = 100;

    // ---- observations -------------------------------------------------------
    std::mutex mutex;
    std::condition_variable idle;
    std::condition_variable started;
    std::vector<std::string> calls;
    std::vector<Lease> cancelled;
    std::vector<std::string> resident;
    std::vector<std::uint64_t> presented;
    std::optional<bool> gate_released;

    void open_latch() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            latch_open_ = true;
        }
        idle.notify_all();
    }

    bool await_started(std::size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return started.wait_for(lock, std::chrono::seconds(10),
            [this, count] { return started_count_ >= count; });
    }

    std::size_t count(std::string const& name) {
        std::lock_guard<std::mutex> lock(mutex);
        std::size_t total = 0;
        for (std::string const& call : calls) {
            if (call == name) {
                ++total;
            }
        }
        return total;
    }

    // ---- Owner --------------------------------------------------------------
    void boot(edge::GatePort& gates) override {
        gates_ = &gates;
        note("boot");
    }

    Point open(Open const&, Ticket const&) override {
        note("open");
        if (stop_open_at_gate) {
            bool const released = arrive(Gate::model_stream_open);
            {
                std::lock_guard<std::mutex> lock(mutex);
                gate_released = released;
            }
            if (!released) {
                throw edge::OwnerFault(Fault{FaultKind::cancelled, Extent::not_applied,
                    "session stopped before this occurrence was released"});
            }
        }
        return open_point;
    }

    Point open_background(OpenBackground const& input, Ticket const& ticket) override {
        note("open_background");
        if (input.opening.turn_id != ticket.owner.turn_id || input.opening.reference != 42) {
            throw edge::OwnerFault(Fault{FaultKind::stale, Extent::not_applied, "unbound background input"});
        }
        return open_point;
    }

    Preflight::Result preflight(Preflight const&, Ticket const&) override {
        note("preflight");
        return advice;
    }

    Merged interject(Interject const& input, Ticket const&) override {
        note("interject");
        return Merged{input.prefix.size()};
    }

    Generate::Result generate(Generate const&, Ticket const&) override {
        note("generate");
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++started_count_;
        }
        started.notify_all();
        if (hold_generate) {
            std::unique_lock<std::mutex> lock(mutex);
            idle.wait(lock, [this] { return latch_open_; });
        }
        std::lock_guard<std::mutex> lock(mutex);
        return DraftRef{++next_draft};
    }

    std::variant<Batch, Answer> accept(Accept const&, Ticket const&) override {
        note("accept");
        return contribution;
    }

    RecordedResult invoke(Invoke const& input, Ticket const&) override {
        note("invoke");
        return RecordedResult{input.id, true};
    }

    Point seal_round(SealRound const&, Ticket const&) override {
        note("seal_round");
        return seal_point;
    }

    Reply::Result reply(Reply const&, Ticket const&) override {
        note("reply");
        return outbox;
    }

    CloseReceipt close_turn(CloseTurn const&, Ticket const&) override {
        note("close_turn");
        return close_receipt;
    }

    UpdatePresented present_update(PresentUpdate const& input, Ticket const&) override {
        note("present_update");
        std::lock_guard<std::mutex> lock(mutex);
        presented.push_back(input.text.value);
        return UpdatePresented{};
    }

    void cancel_generation(Lease const& lease) noexcept override {
        try {
            std::lock_guard<std::mutex> lock(mutex);
            cancelled.push_back(lease);
        } catch (...) {
        }
    }

    void observe_resident(std::string const& projected) override {
        std::lock_guard<std::mutex> lock(mutex);
        resident.push_back(projected);
    }

    void seal_restart_cut() override { note("seal_restart_cut"); }

    ClosePoint checkpoint(std::string const&) override {
        note("checkpoint");
        return shutdown_point;
    }

    void finish_evidence() override { ledger_->observe_finish(); }

    void abort_evidence(std::string const&) noexcept override { ledger_->observe_abort(); }

    void shutdown() noexcept override { ledger_->observe_shutdown(); }

private:
    void note(std::string const& name) {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back(name);
    }

    bool arrive(Gate gate) {
        edge::GatePort* gates = gates_;
        if (gates == nullptr) {
            return false;
        }
        return gates->arrive(gate);
    }

    std::shared_ptr<Ledger> ledger_;
    edge::GatePort* gates_ = nullptr;
    bool latch_open_ = false;
    std::size_t started_count_ = 0;
};

} // namespace pal::native_v1::verifier
