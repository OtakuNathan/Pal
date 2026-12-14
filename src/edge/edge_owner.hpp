#pragma once

#include "pal_native/python_edge.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <variant>

namespace pal::native_v1::edge {

// Everything one isolated Python owner needs to boot. The selection and digest are
// the already-verified FixtureCorpus; the owner opens its own view over those same
// bytes and services, exactly once, on its own thread.
struct OwnerConfig {
    FixtureCorpus corpus;
    std::filesystem::path recovery_root;
    std::filesystem::path evidence_dir;
    std::size_t capacity;
    // True when recovery_root is the same experiment's closed recovery fixture;
    // false for a fresh private directory. The owner never reuses a live writer.
    bool resume;
};

// Fixture-only rendezvous supplied by the edge. A scheduled gate is reached by real
// effect handling, then the owner blocks here until the driver releases that
// occurrence (or the session stops). Never called from the resident loop.
class GatePort {
  public:
    virtual bool arrive(Gate) = 0;
    virtual ~GatePort() = default;
};

// A Python-session diagnostic in the shared fault vocabulary, so bootstrap and
// per-operation failures are reported without parsing prose.
class OwnerFault : public std::runtime_error {
  public:
    explicit OwnerFault(Fault fault)
        : std::runtime_error(fault.diagnostic), fault_(std::move(fault)) {}

    Fault const& fault() const noexcept {
        return fault_;
    }

  private:
    Fault fault_;
};

// The narrow interpreter owner. Exactly one typed call per EffectPort operation plus
// session lifecycle; the fixed schema is pinned and validated once in boot. Nothing
// here probes a Python method or retries an alternate signature. All calls run on the
// owner's single thread; a definitive outcome is returned by value and a fault
// (including a paired tool-domain error) arrives as OwnerFault.
class Owner {
  public:
    virtual ~Owner() = default;

    // Start the pinned interpreter session, validate the fixed schema, open this
    // run's fixture view and evidence writer, then restore encrypted state. Ready
    // only after the restore succeeded; a failure preserves the original point.
    virtual void boot(GatePort& gates) = 0;

    virtual Point open(Open const&, Ticket const&) = 0;
    // The fixture-only owner has no registered background observations. It
    // must refuse rather than convert an opaque internal event to user text.
    virtual Point open_background(OpenBackground const&, Ticket const&) {
        throw OwnerFault(Fault{FaultKind::unsupported, Extent::not_applied,
                               "owner has no background input registry"});
    }
    virtual Preflight::Result preflight(Preflight const&, Ticket const&) = 0;
    virtual Merged interject(Interject const&, Ticket const&) = 0;
    virtual Generate::Result generate(Generate const&, Ticket const&) = 0;
    virtual Compact::Result compact(Compact const&, Ticket const&) {
        throw OwnerFault(
            Fault{FaultKind::unsupported, Extent::not_applied, "fixture owner cannot compact"});
    }
    virtual std::variant<Batch, Answer> accept(Accept const&, Ticket const&) = 0;
    virtual RecordedResult invoke(Invoke const&, Ticket const&) = 0;
    virtual Point seal_round(SealRound const&, Ticket const&) = 0;
    virtual Reply::Result reply(Reply const&, Ticket const&) = 0;
    // Present the continuing text of a confirmed batch once on the opening binding.
    // This is a local presentation update: no reply ID, outbox slot or transport
    // response, so an owner without a separate presentation channel settles it.
    virtual UpdatePresented present_update(PresentUpdate const&, Ticket const&) {
        return UpdatePresented{};
    }
    virtual CloseReceipt close_turn(CloseTurn const&, Ticket const&) = 0;

    // Abandon this unaccepted generation. Never a claim that executing work stopped
    // and never permission to issue another request before it settles.
    // The Portal boundary reports failed draft disposal to the edge worker.
    virtual void cancel_generation(Lease const&) = 0;

    // Canonical post-hook native observation, already projected by project_resident.
    // Called only from the owner thread, never from the resident loop.
    virtual void observe_resident(std::string const& projected_json) = 0;
    // Seal the recoverable evidence cut; only a durable round point may precede it.
    virtual void seal_restart_cut() = 0;
    // Clean shutdown point with no model call. Returns the observed close point.
    virtual ClosePoint checkpoint(std::string const& reason) = 0;
    virtual void finish_evidence() = 0;
    virtual void abort_evidence(std::string const& diagnostic) noexcept = 0;
    virtual void shutdown() noexcept = 0;
};

// Production binding: one in-process pinned Portal CPython session. python_edge.hpp
// forbids a surrogate ABI, so a missing pin is a diagnostic and never a fallback
// interpreter. See edge/README.md for the pinned dependency and its local override.
std::unique_ptr<Owner> open_portal_owner(OwnerConfig config);

} // namespace pal::native_v1::edge
