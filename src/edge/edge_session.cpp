#include "edge_session.hpp"

#include "pal_native/resident.hpp"
#include "sha256.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace pal::native_v1 {
namespace {

using edge::GatePort;
using edge::Owner;
using edge::OwnerConfig;
using edge::OwnerFault;

// Declaration order of Gate drives the slot; four occurrences maximum per state.
constexpr std::size_t kGateCount = 4;
// Bounded native Trace capture between the resident loop and the evidence writer.
constexpr std::size_t kCapturedTraces = 1024;

std::size_t gate_slot(Gate gate) noexcept {
    return static_cast<std::size_t>(gate);
}

// Identity of the writer session a generation belongs to. Effect sequences are
// never reused inside one lease, so a generation is the cancellation unit.
struct LeaseKey {
    std::string turn_id;
    TurnKind kind = TurnKind::chat;
    std::uint64_t generation = 0;

    friend bool operator<(LeaseKey const& left, LeaseKey const& right) {
        return std::tie(left.turn_id, left.kind, left.generation) <
               std::tie(right.turn_id, right.kind, right.generation);
    }
    friend bool operator==(LeaseKey const& left, LeaseKey const& right) {
        return std::tie(left.turn_id, left.kind, left.generation) ==
               std::tie(right.turn_id, right.kind, right.generation);
    }
};

LeaseKey key_of(Lease const& lease) {
    return LeaseKey{lease.turn_id, lease.kind, lease.generation};
}

bool valid_lease(Lease const& lease) noexcept {
    return !lease.turn_id.empty() && lease.generation != 0;
}

bool valid_ticket(Ticket const& ticket) noexcept {
    return valid_lease(ticket.owner) && ticket.sequence != 0;
}

std::string path_text(std::filesystem::path const& path) {
    return path.string();
}

// One recovered session description after the factory validated the immutable inputs.
struct ValidatedConfig {
    OwnerConfig owner;
};

// Validates every immutable input before any service, worker or recovery write is
// attached: digest of the verified package, a positive capacity, and disjoint private
// directories owned by the caller. Missing/mismatched input is a diagnostic.
ValidatedConfig validate_edge_config(EdgeConfig const& config) {
    if (config.capacity == 0) {
        throw std::runtime_error("edge capacity must be a finite positive effect count");
    }
    if (!edge::is_sha256_hex(config.corpus.sha256)) {
        throw std::runtime_error("corpus digest must be 64 lowercase hexadecimal digits");
    }
    std::error_code error;
    if (config.corpus.file.empty() ||
        !std::filesystem::is_regular_file(config.corpus.file, error) || error) {
        throw std::runtime_error("corpus package is not a regular file: " +
                                 path_text(config.corpus.file));
    }
    std::uintmax_t const size = std::filesystem::file_size(config.corpus.file, error);
    if (error || size == 0) {
        throw std::runtime_error("corpus package is empty or unreadable: " +
                                 path_text(config.corpus.file));
    }
    // The corpus is content addressed: read exactly the bytes this run will replay.
    if (edge::sha256_file_hex(config.corpus.file) != config.corpus.sha256) {
        throw std::runtime_error("corpus digest does not match the verified selection for " +
                                 path_text(config.corpus.file));
    }

    if (config.temporary_root.empty() || config.evidence_dir.empty()) {
        throw std::runtime_error("recovery root and evidence directory are both required");
    }
    std::filesystem::path const root =
        std::filesystem::weakly_canonical(config.temporary_root, error);
    if (error) {
        throw std::runtime_error("recovery root is not addressable: " +
                                 path_text(config.temporary_root));
    }
    std::filesystem::path const evidence =
        std::filesystem::weakly_canonical(config.evidence_dir, error);
    if (error) {
        throw std::runtime_error("evidence directory is not addressable: " +
                                 path_text(config.evidence_dir));
    }
    if (root == evidence) {
        throw std::runtime_error("recovery root and evidence directory must be distinct");
    }
    if (config.corpus.file == root || config.corpus.file == evidence) {
        throw std::runtime_error("the immutable corpus package cannot be a mutable root");
    }

    bool const root_exists = std::filesystem::exists(config.temporary_root, error);
    if (error) {
        throw std::runtime_error("recovery root cannot be inspected: " +
                                 path_text(config.temporary_root));
    }
    if (std::filesystem::is_symlink(config.temporary_root, error) || error) {
        throw std::runtime_error("recovery root must not be a symbolic link");
    }
    if (root_exists && !std::filesystem::is_directory(config.temporary_root, error)) {
        throw std::runtime_error("recovery root exists but is not a directory: " +
                                 path_text(config.temporary_root));
    }
    bool const evidence_exists = std::filesystem::exists(config.evidence_dir, error);
    if (error) {
        throw std::runtime_error("evidence directory cannot be inspected: " +
                                 path_text(config.evidence_dir));
    }
    if (std::filesystem::is_symlink(config.evidence_dir, error) || error) {
        throw std::runtime_error("evidence directory must not be a symbolic link");
    }
    // A nonempty evidence run is eligible only for the private restart replay
    // with a nonempty recovery root and this corpus's marker. The evidence owner
    // still verifies the sealed prefix, exact identity, and absence of a writer.
    if (evidence_exists) {
        if (!std::filesystem::is_directory(config.evidence_dir, error) || error) {
            throw std::runtime_error("evidence directory exists but is not a directory: " +
                                     path_text(config.evidence_dir));
        }
    }
    bool const resume = root_exists && !std::filesystem::is_empty(config.temporary_root, error);
    if (error)
        throw std::runtime_error("recovery root contents cannot be inspected");
    bool const evidence_nonempty =
        evidence_exists && !std::filesystem::is_empty(config.evidence_dir, error);
    if (error)
        throw std::runtime_error("evidence directory contents cannot be inspected");
    if (resume || evidence_nonempty) {
        auto const marker = config.evidence_dir / "restart-ready.v1";
        if (!resume || !evidence_nonempty || config.corpus.selection.script != Replay::restart ||
            !std::filesystem::is_regular_file(std::filesystem::symlink_status(marker, error)) ||
            error) {
            throw std::runtime_error("existing recovery or evidence requires a sealed restart cut");
        }
        std::ifstream input(marker, std::ios::binary);
        auto const expected = config.corpus.sha256 + '\n';
        std::string value(expected.size(), '\0');
        if (!input.read(value.data(), static_cast<std::streamsize>(value.size())) ||
            value != expected || input.peek() != std::ifstream::traits_type::eof()) {
            throw std::runtime_error("restart marker does not match the verified corpus digest");
        }
    } else if (!evidence_exists &&
               (!std::filesystem::create_directories(config.evidence_dir, error) || error)) {
        throw std::runtime_error("evidence directory cannot be created: " +
                                 path_text(config.evidence_dir));
    }

    ValidatedConfig validated{};
    validated.owner.corpus = config.corpus;
    validated.owner.recovery_root = config.temporary_root;
    validated.owner.evidence_dir = config.evidence_dir;
    validated.owner.capacity = config.capacity;
    validated.owner.resume = resume;
    return validated;
}

} // namespace

namespace edge {
namespace {

class EdgeSession final : public PythonEdge, public GatePort {
    friend class ::pal::native_v1::PythonEdge;
    ResidentSlot<EffectPort, EdgeSession> effects_{this};

  public:
    EdgeSession(EdgeConfig const& config, OwnerConfig owner_config, std::unique_ptr<Owner> owner)
        : PythonEdge(std::in_place_type<EdgeSession>), owner_config_(std::move(owner_config)),
          owner_(std::move(owner)), capacity_(config.capacity) {}

    ~EdgeSession() override {
        try {
            close_and_join();
        } catch (...) {
            // A destructor reports nothing; the explicit close is the contract.
        }
    }

    EdgeSession(EdgeSession const&) = delete;
    EdgeSession& operator=(EdgeSession const&) = delete;

    // Starts the interpreter owner on its own thread and blocks until the fixed
    // schema, fixture view, evidence writer and encrypted restore succeeded.
    void boot() {
        worker_ = std::thread([this] { run(); });
        std::unique_lock<std::mutex> lock(mutex_);
        boot_cv_.wait(lock, [this] { return boot_known_; });
        std::exception_ptr error = boot_error_;
        lock.unlock();
        if (error) {
            std::rethrow_exception(error);
        }
    }

    Enqueue submit(Effect effect) noexcept {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != Lifecycle::ready) {
                // Opening, draining and closed sessions never issue work.
                return Enqueue::closed;
            }
            if (!well_formed(effect)) {
                return Enqueue::invalid;
            }
            if (outstanding_ >= capacity_) {
                // Full means not issued: no work, no callback, no provider claim.
                return Enqueue::full;
            }
            queue_.push_back(Work{std::move(effect)});
            ++outstanding_;
        } catch (...) {
            return Enqueue::full;
        }
        work_cv_.notify_one();
        return Enqueue::queued;
    }

    void cancel_generation(Ticket ticket) noexcept {
        try {
            bool forward = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (state_ == Lifecycle::closed) {
                    return;
                }
                LeaseKey const key = key_of(ticket.owner);
                if (!cancelled_.insert(key).second) {
                    return; // already abandoned: cancellation is idempotent
                }
                retire_handles_of(key);
                pending_cancels_.push_back(ticket.owner);
                forward = true;
            }
            if (forward) {
                work_cv_.notify_one();
            }
        } catch (...) {
            // A cancellation request is best effort for bookkeeping only; the
            // generation is never published without a matching terminal.
        }
    }

    void observe_native(Trace const& trace) noexcept override {
        try {
            std::lock_guard<std::mutex> lock(capture_mutex_);
            if (capture_count_ == capture_.size()) {
                capture_lost_.store(true, std::memory_order_relaxed);
                return;
            }
            std::size_t const slot = (capture_head_ + capture_count_) % capture_.size();
            capture_[slot] = Captured{trace.observation, trace.round};
            ++capture_count_;
        } catch (...) {
            // Losing one observation makes evidence incomplete, never a result.
            capture_lost_.store(true, std::memory_order_relaxed);
        }
    }

    bool wait_at(Gate gate) override {
        std::size_t const slot = gate_slot(gate);
        std::unique_lock<std::mutex> lock(mutex_);
        gate_cv_.wait(lock, [this, slot] {
            return gates_stopped_ || gates_[slot].reached > gates_[slot].consumed;
        });
        if (gates_stopped_ && gates_[slot].reached <= gates_[slot].consumed) {
            return false;
        }
        ++gates_[slot].consumed;
        return true;
    }

    void release(Gate gate) override {
        std::size_t const slot = gate_slot(gate);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            GateState& state = gates_[slot];
            // A release never becomes an unbounded credit for a later occurrence.
            if (state.released < state.reached) {
                ++state.released;
            }
        }
        gate_cv_.notify_all();
    }

    // GatePort: reached by real effect handling on the owner thread, then held until
    // the driver releases this occurrence. Returns false when the session stopped.
    bool arrive(Gate gate) override {
        std::size_t const slot = gate_slot(gate);
        std::unique_lock<std::mutex> lock(mutex_);
        GateState& state = gates_[slot];
        ++state.reached;
        gate_cv_.notify_all();
        gate_cv_.wait(lock,
                      [this, &state] { return gates_stopped_ || state.released >= state.reached; });
        return !gates_stopped_;
    }

    EdgeClose close_and_join() override {
        std::unique_lock<std::mutex> lock(mutex_);
        if (close_reported_) {
            return close_report_;
        }
        close_reported_ = true;
        state_ = Lifecycle::draining;
        gates_stopped_ = true;
        gate_cv_.notify_all();
        done_cv_.wait(lock, [this] { return outstanding_ == 0; });
        stop_requested_ = true;
        work_cv_.notify_all();
        lock.unlock();
        if (worker_.joinable()) {
            worker_.join();
        }
        lock.lock();
        state_ = Lifecycle::closed;
        EdgeClose report{};
        report.checkpoint =
            shutdown_point_ == ClosePoint::saved ? Persistence::saved : Persistence::degraded;
        report.unresolved = unresolved_;
        if (shutdown_point_ == ClosePoint::not_attempted) {
            report.unresolved.push_back(Fault{FaultKind::closure_pending, Extent::not_applied,
                                              "clean shutdown checkpoint was not attempted"});
        } else if (shutdown_point_ == ClosePoint::unconfirmed) {
            report.unresolved.push_back(Fault{FaultKind::transport, Extent::uncertain,
                                              "clean shutdown checkpoint was not observed"});
        }
        close_report_ = report;
        return report;
    }

  private:
    enum class Lifecycle { opening, ready, draining, closed };

    struct Work {
        Effect effect;
        bool delivered = false;
    };

    struct Captured {
        TraceObservation observation;
        std::optional<std::uint64_t> round;
    };

    struct GateState {
        std::size_t reached = 0;
        std::size_t consumed = 0;
        std::size_t released = 0;
    };

    // ---- owner thread -------------------------------------------------------

    void run() {
        if (!boot_owner()) {
            return;
        }
        try {
            dispatch_loop();
        } catch (...) {
            worker_failed_ = true;
        }
        finish_owner();
    }

    bool boot_owner() {
        std::exception_ptr error;
        try {
            owner_->boot(*this);
        } catch (...) {
            error = std::current_exception();
        }
        if (error) {
            try {
                owner_->abort_evidence("edge bootstrap failed");
                owner_->shutdown();
            } catch (...) {
            }
            std::lock_guard<std::mutex> lock(mutex_);
            boot_error_ = error;
            boot_known_ = true;
            state_ = Lifecycle::closed;
            boot_cv_.notify_all();
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            state_ = Lifecycle::ready;
            boot_known_ = true;
        }
        boot_cv_.notify_all();
        return true;
    }

    void dispatch_loop() {
        for (;;) {
            std::optional<Work> work;
            std::vector<Lease> cancels;
            bool stopping = false;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                for (;;) {
                    if (!pending_cancels_.empty()) {
                        cancels.assign(pending_cancels_.begin(), pending_cancels_.end());
                        pending_cancels_.clear();
                        break;
                    }
                    if (!queue_.empty()) {
                        work.emplace(std::move(queue_.front()));
                        queue_.pop_front();
                        break;
                    }
                    if (stop_requested_) {
                        stopping = true;
                        break;
                    }
                    work_cv_.wait(lock);
                }
            }
            if (!cancels.empty()) {
                for (Lease const& lease : cancels) {
                    try {
                        owner_->cancel_generation(lease);
                    } catch (...) {
                        // Portal teardown is independent of the provider submission receipt.
                        std::lock_guard<std::mutex> lock(mutex_);
                        unresolved_.push_back({FaultKind::transport, Extent::uncertain,
                                               "generation draft cleanup was not confirmed"});
                    }
                }
                continue;
            }
            if (stopping) {
                return;
            }
            drain_capture();
            run_work(*work);
            drain_capture();
        }
    }

    void finish_owner() {
        // The last captured native observations are written before the writer is
        // finalized; losing them would silently falsify the run's evidence.
        drain_capture();
        ClosePoint point = ClosePoint::not_attempted;
        bool const evidence_ok = !capture_lost_.load(std::memory_order_relaxed) && !worker_failed_;
        if (owner_) {
            if (!worker_failed_) {
                try {
                    // Clean-shutdown point with no model call and no tool issue.
                    point = owner_->checkpoint("clean_shutdown");
                } catch (...) {
                    point = ClosePoint::unconfirmed;
                }
            }
            if (evidence_ok && point != ClosePoint::unconfirmed) {
                try {
                    owner_->finish_evidence();
                } catch (std::exception const& error) {
                    std::string const diagnostic =
                        std::string("evidence finalization failed: ") + error.what();
                    owner_->abort_evidence(diagnostic);
                    std::lock_guard<std::mutex> lock(mutex_);
                    unresolved_.push_back(
                        Fault{FaultKind::transport, Extent::uncertain, diagnostic});
                } catch (...) {
                    try {
                        owner_->abort_evidence("evidence finalization failed");
                    } catch (...) {
                    }
                }
            } else {
                try {
                    owner_->abort_evidence(capture_lost_.load(std::memory_order_relaxed)
                                               ? "resident capture lost"
                                               : "edge worker failed");
                } catch (...) {
                }
            }
            try {
                owner_->shutdown();
            } catch (...) {
            }
        }
        std::lock_guard<std::mutex> lock(mutex_);
        shutdown_point_ = point;
    }

    // Feeds the bounded native capture to the single evidence writer, off the
    // resident loop. A projection or writer failure only marks capture incomplete.
    void drain_capture() {
        for (;;) {
            std::optional<Captured> captured;
            {
                std::lock_guard<std::mutex> lock(capture_mutex_);
                if (capture_count_ == 0) {
                    return;
                }
                captured = std::move(capture_[capture_head_]);
                capture_[capture_head_].reset();
                capture_head_ = (capture_head_ + 1) % capture_.size();
                --capture_count_;
            }
            try {
                // detail is diagnostic prose and is never retained as evidence.
                Trace trace{captured->observation, captured->round, std::string{}};
                owner_->observe_resident(project_resident(trace));
            } catch (...) {
                capture_lost_.store(true, std::memory_order_relaxed);
            }
        }
    }

    void run_work(Work& work) {
        try {
            std::visit(
                [this, &work](auto const& request) {
                    using Op = std::decay_t<decltype(request.input)>;
                    complete<Op>(work, settle<Op>(request.input, request.ticket), request.finish);
                },
                work.effect);
        } catch (...) {
            std::visit(
                [this, &work](auto const& request) {
                    using Op = std::decay_t<decltype(request.input)>;
                    if constexpr (std::is_same_v<Op, CloseTurn>) {
                        complete<Op>(work,
                                     CloseReceipt{CloseUnconfirmed{"edge worker failure"},
                                                  ClosePoint::unconfirmed,
                                                  CloseDiagnostic{FaultKind::transport,
                                                                  "edge worker failure"}},
                                     request.finish);
                    } else {
                        complete<Op>(work,
                                     Terminal<Op>(Fault{FaultKind::transport, Extent::uncertain,
                                                        "edge worker failure"}),
                                     request.finish);
                    }
                },
                work.effect);
        }
    }

    // Commit a private handle or observe abandonment at the same lock boundary.
    // A cancelled draft proves submission, but never grants Accept. Faults from
    // the owner already carry their own submission extent and bypass this path.
    Terminal<Generate> stage_generation(Generate::Result result, LeaseKey key) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto const* draft = std::get_if<DraftRef>(&result);
        if (cancelled_.contains(key)) {
            if (draft)
                return Fault{FaultKind::cancelled, Extent::applied,
                             "generation abandoned after provider submission"};
            Fault fault{FaultKind::cancelled, Extent::uncertain,
                        "generation abandoned without submission evidence"};
            unresolved_.push_back(fault);
            return fault;
        }
        if (draft)
            live_drafts_[draft->value] = std::move(key);
        else if (auto const* failure = std::get_if<TerminalFailure>(&result))
            live_texts_[failure->explanation.value] = std::move(key);
        return result;
    }

    template <class Op>
    void complete(Work& work, Terminal<Op> terminal,
                  std::function<void(Terminal<Op>)> const& finish) {
        if (work.delivered) {
            return;
        }
        if constexpr (std::is_same_v<Op, Generate>) {
            if (auto* result = std::get_if<Generate::Result>(&terminal)) {
                auto key = key_of(std::get<Request<Generate>>(work.effect).ticket.owner);
                terminal = stage_generation(std::move(*result), std::move(key));
            } else
                record_unresolved<Generate>(terminal);
        }
        work.delivered = true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (outstanding_ > 0) {
                --outstanding_;
            }
        }
        done_cv_.notify_all();
        if constexpr (!std::is_same_v<Op, Generate>) {
            try {
                record_unresolved<Op>(terminal);
                retire_handles<Op>(terminal, std::get<Request<Op>>(work.effect).ticket);
            } catch (...) {
                capture_lost_.store(true, std::memory_order_relaxed);
            }
        }
        if (finish) {
            finish(std::move(terminal));
        }
    }

    // An admitted operation always produces exactly one terminal, and a generation
    // cancelled before issue is never run.
    template <class Op> Terminal<Op> settle(Op const& input, Ticket const& ticket) {
        bool const cancelled_before = is_cancelled(ticket.owner);
        if constexpr (!std::is_same_v<Op, CloseTurn>) {
            if (cancelled_before) {
                return Fault{FaultKind::cancelled, Extent::not_applied,
                             "generation abandoned before issue"};
            }
        }
        Terminal<Op> terminal = call_owner(input, ticket);
        // Generate is fenced at handle publication under the cancellation lock.
        if constexpr (!std::is_same_v<Op, CloseTurn> && !std::is_same_v<Op, Generate>) {
            if (!cancelled_before && is_cancelled(ticket.owner)) {
                // A cancellation landed while this operation ran: its late data must
                // not publish, and the crossing extent is no longer provable.
                terminal = Fault{FaultKind::cancelled, Extent::uncertain,
                                 "generation abandoned during execution"};
            }
        }
        return terminal;
    }

    template <class Op> Terminal<Op> call_owner(Op const& input, Ticket const& ticket) {
        try {
            if constexpr (std::is_same_v<Op, Open>) {
                return owner_->open(input, ticket);
            } else if constexpr (std::is_same_v<Op, OpenBackground>) {
                return owner_->open_background(input, ticket);
            } else if constexpr (std::is_same_v<Op, Preflight>) {
                return owner_->preflight(input, ticket);
            } else if constexpr (std::is_same_v<Op, Interject>) {
                return owner_->interject(input, ticket);
            } else if constexpr (std::is_same_v<Op, Generate>) {
                return owner_->generate(input, ticket);
            } else if constexpr (std::is_same_v<Op, Compact>) {
                return owner_->compact(input, ticket);
            } else if constexpr (std::is_same_v<Op, Accept>) {
                return owner_->accept(input, ticket);
            } else if constexpr (std::is_same_v<Op, Invoke>) {
                return owner_->invoke(input, ticket);
            } else if constexpr (std::is_same_v<Op, SealRound>) {
                return owner_->seal_round(input, ticket);
            } else if constexpr (std::is_same_v<Op, Reply>) {
                return owner_->reply(input, ticket);
            } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
                return owner_->present_update(input, ticket);
            } else {
                return owner_->close_turn(input, ticket);
            }
        } catch (OwnerFault const& fault) {
            if constexpr (std::is_same_v<Op, CloseTurn>) {
                // Both close stages stay reportable: unknown means unconfirmed.
                return CloseReceipt{CloseUnconfirmed{fault.fault().diagnostic},
                                    ClosePoint::unconfirmed,
                                    CloseDiagnostic{fault.fault().kind, fault.fault().diagnostic}};
            } else {
                return fault.fault();
            }
        } catch (std::exception const& error) {
            if constexpr (std::is_same_v<Op, CloseTurn>) {
                return CloseReceipt{CloseUnconfirmed{error.what()}, ClosePoint::unconfirmed,
                                    CloseDiagnostic{FaultKind::transport, error.what()}};
            } else {
                return Fault{FaultKind::transport, Extent::uncertain,
                             std::string("python owner fault: ") + error.what()};
            }
        } catch (...) {
            if constexpr (std::is_same_v<Op, CloseTurn>) {
                return CloseReceipt{CloseUnconfirmed{"python owner fault"}, ClosePoint::unconfirmed,
                                    CloseDiagnostic{FaultKind::transport, "python owner fault"}};
            } else {
                return Fault{FaultKind::transport, Extent::uncertain, "python owner fault"};
            }
        }
    }

    template <class Op> void record_unresolved(Terminal<Op> const& terminal) {
        std::vector<Fault> faults;
        if constexpr (std::is_same_v<Op, CloseTurn>) {
            if (auto const* pending = std::get_if<ClosePending>(&terminal.memory)) {
                // ClosePending is a KNOWN unclosed turn: the RAM settlement boundary
                // provably was not crossed, which is what keeps it retryable cleanup
                // rather than a terminal fence (effects.hpp CloseTurn extent).
                faults.push_back(
                    Fault{FaultKind::closure_pending, Extent::not_applied, pending->reason});
            } else if (auto const* open = std::get_if<CloseUnconfirmed>(&terminal.memory)) {
                faults.push_back(
                    Fault{FaultKind::closure_pending, Extent::uncertain, open->reason});
            }
            if (terminal.checkpoint == ClosePoint::unconfirmed) {
                faults.push_back(Fault{FaultKind::transport, Extent::uncertain,
                                       "close checkpoint was not observed"});
            }
        } else if (auto const* fault = std::get_if<Fault>(&terminal)) {
            // not_applied proves the boundary was not crossed, so it is not
            // unresolved work; anything else stays diagnosable after teardown.
            if (fault->extent != Extent::not_applied) {
                faults.push_back(*fault);
            }
        }
        if (faults.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (Fault& fault : faults) {
            unresolved_.push_back(std::move(fault));
        }
    }

    // Handles are session-scoped references, never addresses: they are released on
    // consumption, abandonment or matching teardown, and cannot cross a generation.
    template <class Op> void retire_handles(Terminal<Op> const& terminal, Ticket const& ticket) {
        LeaseKey const owner_key = key_of(ticket.owner);
        std::lock_guard<std::mutex> lock(mutex_);
        if constexpr (std::is_same_v<Op, Preflight>) {
            if (auto const* result = std::get_if<Preflight::Result>(&terminal))
                if (auto const* failure = std::get_if<TerminalFailure>(result))
                    live_texts_[failure->explanation.value] = owner_key;
        } else if constexpr (std::is_same_v<Op, Compact>) {
            if (auto const* result = std::get_if<Compact::Result>(&terminal))
                if (auto const* refusal = std::get_if<CompactionRefused>(result))
                    live_texts_[refusal->explanation.value] = owner_key;
        } else if constexpr (std::is_same_v<Op, Accept>) {
            // The staged draft is adopted or discarded exactly once.
            retire_handles_of(owner_key);
            if (auto const* result = std::get_if<typename Accept::Result>(&terminal)) {
                std::visit(
                    [this, &owner_key](auto const& value) {
                        using Value = std::decay_t<decltype(value)>;
                        if constexpr (std::is_same_v<Value, Batch>) {
                            live_batches_[value.handle.value] = owner_key;
                            if (auto const* text = std::get_if<MidTextRef>(&value.mid_text)) {
                                live_mid_texts_[text->value] = owner_key;
                            }
                        } else {
                            live_texts_[value.final_text.value] = owner_key;
                        }
                    },
                    *result);
            }
        } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
            // The continuing text is presented once; the reference is consumed.
            if (auto const* presented = std::get_if<UpdatePresented>(&terminal)) {
                (void)presented;
                drop_where(live_mid_texts_, owner_key);
            }
        } else if constexpr (std::is_same_v<Op, SealRound>) {
            // A sealed round ends its draft/batch/continuing-text references, but the
            // terminal answer reference is consumed by the Reply that follows the seal.
            drop_where(live_drafts_, owner_key);
            drop_where(live_batches_, owner_key);
            drop_where(live_mid_texts_, owner_key);
        } else if constexpr (std::is_same_v<Op, CloseTurn>) {
            // Closing the turn ends every live reference of that generation.
            retire_handles_of(owner_key);
        }
    }

    void retire_handles_of(LeaseKey const& key) {
        drop_where(live_drafts_, key);
        drop_where(live_batches_, key);
        drop_where(live_mid_texts_, key);
        drop_where(live_texts_, key);
    }

    static void drop_where(std::map<std::uint64_t, LeaseKey>& table, LeaseKey const& key) {
        for (auto item = table.begin(); item != table.end();) {
            item = item->second == key ? table.erase(item) : std::next(item);
        }
    }

    bool handle_live(std::map<std::uint64_t, LeaseKey> const& table, std::uint64_t value,
                     LeaseKey const& key) const {
        if (value == 0) {
            return false;
        }
        auto const found = table.find(value);
        return found != table.end() && found->second == key;
    }

    bool is_cancelled(Lease const& lease) {
        std::lock_guard<std::mutex> lock(mutex_);
        return cancelled_.count(key_of(lease)) != 0;
    }

    bool well_formed(Effect const& effect) const {
        return std::visit(
            [this](auto const& request) {
                using Op = std::decay_t<decltype(request.input)>;
                if (!valid_ticket(request.ticket)) {
                    return false;
                }
                LeaseKey const key = key_of(request.ticket.owner);
                Op const& op = request.input;
                if constexpr (std::is_same_v<Op, Open>) {
                    return request.ticket.owner.kind == TurnKind::chat && op.opening.text &&
                           !op.opening.message_id.empty() && !op.opening.binding.empty();
                } else if constexpr (std::is_same_v<Op, OpenBackground>) {
                    return request.ticket.owner.kind == TurnKind::background &&
                           op.opening.reference != 0 &&
                           op.opening.turn_id == request.ticket.owner.turn_id;
                } else if constexpr (std::is_same_v<Op, Preflight> ||
                                     std::is_same_v<Op, Generate>) {
                    return true;
                } else if constexpr (std::is_same_v<Op, Interject>) {
                    if (request.ticket.owner.kind != TurnKind::chat || op.prefix.empty()) {
                        return false;
                    }
                    std::set<std::string> seen;
                    for (UserInput const& input : op.prefix) {
                        if (!input.text || input.message_id.empty() ||
                            !seen.insert(input.message_id).second) {
                            return false;
                        }
                    }
                    return true;
                } else if constexpr (std::is_same_v<Op, Accept>) {
                    return handle_live(live_drafts_, op.draft.value, key);
                } else if constexpr (std::is_same_v<Op, Invoke>) {
                    if (op.id.value.empty() || !op.position.valid()) {
                        return false;
                    }
                    return handle_live(live_batches_, op.batch.value, key);
                } else if constexpr (std::is_same_v<Op, SealRound>) {
                    if (auto const* batch = std::get_if<BatchRef>(&op.round)) {
                        return handle_live(live_batches_, batch->value, key);
                    }
                    return true;
                } else if constexpr (std::is_same_v<Op, PresentUpdate>) {
                    return handle_live(live_mid_texts_, op.text.value, key);
                } else if constexpr (std::is_same_v<Op, Reply>) {
                    return handle_live(live_texts_, op.text.value, key);
                } else {
                    return true; // CloseTurn: no session-scoped input handle
                }
            },
            effect);
    }

    OwnerConfig owner_config_;
    std::unique_ptr<Owner> owner_;
    std::thread worker_;
    std::size_t const capacity_;

    std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable done_cv_;
    std::condition_variable gate_cv_;
    std::condition_variable boot_cv_;
    Lifecycle state_ = Lifecycle::opening;
    bool boot_known_ = false;
    std::exception_ptr boot_error_;
    bool stop_requested_ = false;
    bool worker_failed_ = false;
    bool gates_stopped_ = false;
    bool close_reported_ = false;
    std::size_t outstanding_ = 0;
    std::deque<Work> queue_;
    std::deque<Lease> pending_cancels_;
    std::array<GateState, kGateCount> gates_{};
    std::set<LeaseKey> cancelled_;
    std::map<std::uint64_t, LeaseKey> live_drafts_;
    std::map<std::uint64_t, LeaseKey> live_batches_;
    std::map<std::uint64_t, LeaseKey> live_mid_texts_;
    std::map<std::uint64_t, LeaseKey> live_texts_;
    std::vector<Fault> unresolved_;
    ClosePoint shutdown_point_ = ClosePoint::not_attempted;
    EdgeClose close_report_{};

    std::mutex capture_mutex_;
    std::array<std::optional<Captured>, kCapturedTraces> capture_{};
    std::size_t capture_head_ = 0;
    std::size_t capture_count_ = 0;
    std::atomic<bool> capture_lost_{false};
};

} // namespace

std::unique_ptr<PythonEdge> open_session_with_owner(EdgeConfig const& config,
                                                    std::unique_ptr<Owner> owner) {
    ValidatedConfig const validated = validate_edge_config(config);
    auto session = std::make_unique<EdgeSession>(config, validated.owner, std::move(owner));
    session->boot();
    return session;
}

} // namespace edge

std::unique_ptr<PythonEdge> PythonEdge::open(EdgeConfig const& config) {
    // Immutable inputs are validated, and the digest re-read, before any service,
    // interpreter session or recovery write is attached. A failed binding or restore
    // throws a diagnostic and leaves the original recovery data untouched.
    ValidatedConfig const validated = validate_edge_config(config);
    auto owner = edge::open_portal_owner(validated.owner);
    auto session = std::make_unique<edge::EdgeSession>(config, validated.owner, std::move(owner));
    session->boot();
    return session;
}

} // namespace pal::native_v1
