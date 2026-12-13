#pragma once
#include "../model/manager_replay_ledger.hpp"
namespace portal::pal_live {
namespace manager_replay = ::pal::native_v1::model::manager_replay;
class ManagerReplayLedger {
    manager_replay::Owner owner_;

  public:
    ManagerReplayLedger(unsigned version, unsigned limit) : owner_(version, limit) {}
    manager_replay::Stats stats() const {
        return owner_.stats();
    }
    manager_replay::Seeded seeded(std::string scope) const {
        return owner_.seeded(std::move(scope));
    }
    unsigned seed(std::string scope, manager_replay::Strings values) {
        return static_cast<unsigned>(owner_.seed(std::move(scope), std::move(values)));
    }
    unsigned remember(std::string scope, std::string proof) {
        return static_cast<unsigned>(owner_.remember(std::move(scope), std::move(proof)));
    }
    unsigned verify(std::string scope, manager_replay::Strings values) const {
        return static_cast<unsigned>(owner_.verify(std::move(scope), std::move(values)));
    }
    unsigned reserve(std::string identity, std::string scope) {
        return static_cast<unsigned>(owner_.reserve(std::move(identity), std::move(scope)));
    }
    unsigned join(std::string identity) {
        return static_cast<unsigned>(owner_.join(std::move(identity)));
    }
    unsigned retain(manager_replay::Strings scopes) {
        return static_cast<unsigned>(owner_.retain(std::move(scopes)));
    }
    unsigned clear() {
        return static_cast<unsigned>(owner_.clear());
    }
};
}
