#pragma once

// Developer test double for the interpreter owner seam. It is compiled only into the
// developer test executable; the production path is open_portal_owner (pinned Portal).

#include "edge/edge_owner.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace pal::native_v1::edge::test {

class FakeOwner final : public Owner {
public:
    // ---- controls -----------------------------------------------------------
    // When set, the named operation holds until the test opens the latch.
    bool hold_generate = false;
    // When true, open() reaches the model_stream_open fixture gate.
    bool open_reaches_gate = false;
    Point open_point{Persistence::saved};
    Point seal_point{Persistence::saved};
    OutboxAccepted outbox{"reply:1"};
    int presents = 0;
    std::variant<Prepared, NeedsCompaction> preflight_result{Prepared{}};
    std::variant<Batch, Answer> accept_result{Batch{BatchRef{7}, std::vector<CallId>{CallId{"call:1"}}, std::monostate{}}};
    bool invoke_tool_ok = true;
    CloseReceipt close_receipt{MemoryClosed{}, ClosePoint::saved, std::nullopt};
    ClosePoint shutdown_point = ClosePoint::saved;

    // ---- observations -------------------------------------------------------
    std::mutex mutex;
    std::condition_variable idle;
    std::condition_variable started_cv;
    std::condition_variable cancel_cv;
    std::vector<std::string> calls;
    std::vector<Lease> cancelled_generations;
    std::vector<std::string> resident_observations;
    int opens = 0;
    int finishes = 0;
    int aborts = 0;
    int shutdowns = 0;
    int generate_started = 0;
    std::string abort_reason;
    std::uint64_t next_draft = 1;

    void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        calls.clear();
        cancelled_generations.clear();
        resident_observations.clear();
        opens = finishes = aborts = shutdowns = 0;
        presents = 0;
        generate_started = 0;
        abort_reason.clear();
        next_draft = 1;
        hold_generate = false;
        open_reaches_gate = false;
        latch_open = false;
    }

    void open_latch() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            latch_open = true;
        }
        idle.notify_all();
    }

    // Waits until `count` generate bodies actually started on the owner thread.
    bool await_generate_started(int count) {
        std::unique_lock<std::mutex> lock(mutex);
        return started_cv.wait_for(lock, std::chrono::seconds(10),
            [this, count] { return generate_started >= count; });
    }

    bool saw(std::string const& name) {
        std::lock_guard<std::mutex> lock(mutex);
        for (std::string const& call : calls) {
            if (call == name) {
                return true;
            }
        }
        return false;
    }

    std::size_t count(std::string const& name) {
        std::lock_guard<std::mutex> lock(mutex);
        std::size_t total = 0;
        for (std::string const& call : calls) {
            total += call == name ? 1 : 0;
        }
        return total;
    }

    // ---- Owner --------------------------------------------------------------
    void boot(GatePort& gates) override {
        gates_ = &gates;
        note("boot");
    }

    Point open(Open const&, Ticket const&) override {
        note("open");
        if (open_reaches_gate) {
            gates_->arrive(Gate::model_stream_open);
        }
        return open_point;
    }

    std::variant<Prepared, NeedsCompaction> preflight(Preflight const&, Ticket const&) override {
        note("preflight");
        return preflight_result;
    }

    Merged interject(Interject const& input, Ticket const&) override {
        note("interject");
        return Merged{input.prefix.size()};
    }

    DraftRef generate(Generate const&, Ticket const&) override {
        note("generate");
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++generate_started;
        }
        started_cv.notify_all();
        wait_if_held();
        std::lock_guard<std::mutex> lock(mutex);
        return DraftRef{next_draft++};
    }

    std::variant<Batch, Answer> accept(Accept const&, Ticket const&) override {
        note("accept");
        return accept_result;
    }

    RecordedResult invoke(Invoke const& input, Ticket const&) override {
        note("invoke");
        return RecordedResult{input.id, invoke_tool_ok};
    }

    Point seal_round(SealRound const&, Ticket const&) override {
        note("seal_round");
        return seal_point;
    }

    OutboxAccepted reply(Reply const&, Ticket const&) override {
        note("reply");
        return outbox;
    }

    UpdatePresented present_update(PresentUpdate const&, Ticket const&) override {
        note("present_update");
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++presents;
        }
        return UpdatePresented{};
    }

    CloseReceipt close_turn(CloseTurn const&, Ticket const&) override {
        note("close_turn");
        return close_receipt;
    }

    void cancel_generation(Lease const& lease) noexcept override {
        {
            std::lock_guard<std::mutex> lock(mutex);
            cancelled_generations.push_back(lease);
        }
        cancel_cv.notify_all();
    }

    bool await_cancellations(std::size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return cancel_cv.wait_for(lock, std::chrono::seconds(10),
            [this, count] { return cancelled_generations.size() >= count; });
    }

    void observe_resident(std::string const& projected_json) override {
        std::lock_guard<std::mutex> lock(mutex);
        resident_observations.push_back(projected_json);
    }

    void seal_restart_cut() override { note("seal_restart_cut"); }

    ClosePoint checkpoint(std::string const&) override {
        note("checkpoint");
        return shutdown_point;
    }

    void finish_evidence() override {
        std::lock_guard<std::mutex> lock(mutex);
        ++finishes;
    }

    void abort_evidence(std::string const& diagnostic) noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        ++aborts;
        abort_reason = diagnostic;
    }

    void shutdown() noexcept override {
        std::lock_guard<std::mutex> lock(mutex);
        ++shutdowns;
    }

private:
    void note(std::string const& name) {
        std::lock_guard<std::mutex> lock(mutex);
        calls.push_back(name);
    }

    void wait_if_held() {
        if (!hold_generate) {
            return;
        }
        std::unique_lock<std::mutex> lock(mutex);
        idle.wait(lock, [this] { return latch_open; });
    }

    GatePort* gates_ = nullptr;
    bool latch_open = false;
};

} // namespace pal::native_v1::edge::test
