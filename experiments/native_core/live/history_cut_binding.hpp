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
  ::pal::native_v1::history::ReadReceipt read() { return owner_.read(); }
  ::pal::native_v1::history::PrepareReceipt prepare(int kind, OwnerStamp const& expected, OwnerStamp next) {
    return owner_.prepare(static_cast<::pal::native_v1::history::Change>(kind), expected, std::move(next));
  }
  int publish(Ticket ticket) noexcept { return static_cast<int>(owner_.publish(ticket)); }
  int abort(Ticket ticket) noexcept { return static_cast<int>(owner_.abort(ticket)); }
};
}
