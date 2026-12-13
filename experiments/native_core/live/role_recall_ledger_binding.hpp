#pragma once
#include "../history/role_recall_ledger.hpp"
namespace portal::pal_live {
namespace rr = ::pal::native_v1::history::role_recall;
class RoleRecallLedger {
    rr::Owner owner_;

  public:
    explicit RoleRecallLedger(unsigned version) : owner_(version) {}
    unsigned record(rr::Batch value) {
        return static_cast<unsigned>(owner_.record(std::move(value)));
    }
    unsigned assign(std::string identity, std::string ref) {
        return static_cast<unsigned>(owner_.assign(std::move(identity), std::move(ref)));
    }
    unsigned erase(std::string identity) {
        return static_cast<unsigned>(owner_.erase(std::move(identity)));
    }
    unsigned remove(rr::Identities value) {
        return static_cast<unsigned>(owner_.remove(std::move(value)));
    }
    unsigned clear() {
        return static_cast<unsigned>(owner_.clear());
    }
    unsigned restore(std::string raw) {
        return static_cast<unsigned>(owner_.restore(std::move(raw)));
    }
    rr::CountReceipt count() const {
        return owner_.count();
    }
    rr::RowsReceipt read() const {
        return owner_.read();
    }
    rr::SourcesReceipt sources(rr::Identities value) const {
        return owner_.sources(std::move(value));
    }
};
}
