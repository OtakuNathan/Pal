#pragma once
#include "history_cut.hpp"

// Synchronous owner-local Portal adapter; no FF hop and no JSON envelope.
// The Python business owner has the GIL and uses this instance only on its
// own loop. The actual value/transaction authority remains C++.
namespace portal::pal_live {
class HistoryCut {
    using OwnerStamp = ::pal::native_v1::history::OwnerStamp;
    using Ticket = ::pal::native_v1::history::Ticket;
    ::pal::native_v1::history::CutAuthority owner_;

  public:
    explicit HistoryCut(OwnerStamp initial) : owner_(std::move(initial)) {}
    ::pal::native_v1::history::ReadReceipt read() {
        return owner_.read();
    }
    ::pal::native_v1::history::CheckpointFacts checkpoint_facts() {
        return owner_.checkpoint_facts();
    }
    ::pal::native_v1::history::PrepareReceipt prepare(int kind, OwnerStamp const& expected,
                                                      OwnerStamp next) {
        return owner_.prepare(static_cast<::pal::native_v1::history::Change>(kind), &expected,
                              std::move(next));
    }
    ::pal::native_v1::history::PrepareReceipt prepare_install(OwnerStamp const& expected,
                                                              OwnerStamp next,
                                                              std::string const& run,
                                                              std::string const& candidate) {
        return owner_.prepare(::pal::native_v1::history::Change::install, &expected,
                              std::move(next), run, candidate);
    }
    int open_run(std::string id, OwnerStamp const& expected) {
        return static_cast<int>(owner_.open_run(std::move(id), &expected));
    }
    ::pal::native_v1::history::RunReceipt read_run(std::string const& id) {
        return owner_.read_run(id);
    }
    int ready_run(std::string const& id, std::string candidate) noexcept {
        return static_cast<int>(owner_.ready_run(id, std::move(candidate)));
    }
    int close_run(std::string const& id, bool cancelled) noexcept {
        return static_cast<int>(owner_.close_run(id, cancelled));
    }
    int check_publish(Ticket ticket) noexcept {
        return static_cast<int>(owner_.check_publish(ticket));
    }
    ::pal::native_v1::history::PublishReceipt publish(Ticket ticket) noexcept {
        return owner_.publish(ticket);
    }
    int abort(Ticket ticket) noexcept {
        return static_cast<int>(owner_.abort(ticket));
    }
};
}
